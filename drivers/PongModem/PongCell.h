/* SPDX-License-Identifier: APSL-2.0 */
/* The modem's data session as an Ethernet link, for the DHCP client iOS already runs on such links: a made-up router answers ARP for
 * every address and DHCP with the session's address and DNS servers, and everything else sent to it goes to the modem. IPv4 only.
 * Adapted from hackios-xnu-kernel-darwin's drivers/modem/cell.c (license: ../PongSensors/LICENSE.APSL-2.0). No XNU dependency, no state:
 * host-tested in tests/test_pong_modem.c. */
#ifndef PONG_CELL_H
#define PONG_CELL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const uint8_t pong_cell_mac[6] = {0x02, 'p', 'o', 'n', 'g', 1}, pong_cell_router[6] = {0x02, 'p', 'o', 'n', 'g', 2};
struct PongCellLink { uint32_t address, mask, router, dns1, dns2, mtu; };  /* host order; address 0: no session */
enum PongCellVerdict { PongCellDrop, PongCellAnswer, PongCellForward };
enum { PongCellReply = 14 + 20 + 8 + 240 + 64 };

static inline uint32_t pong_be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline uint32_t pong_be32(const uint8_t *p) { return pong_be16(p) << 16 | pong_be16(p + 2); }
static inline void pong_put_be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void pong_put_be32(uint8_t *p, uint32_t v) { pong_put_be16(p, v >> 16); pong_put_be16(p + 2, v); }

/* The network's own mask and gateway need not hold the address, which DHCP cannot express. Every packet goes to the modem anyway, so the
 * link is a /24 around the address, or as much wider as keeps the address from being that subnet's first or last. */
static inline struct PongCellLink pong_cell_link(uint32_t address, uint32_t dns1, uint32_t dns2, uint32_t mtu) {
    struct PongCellLink l = {address, 0xffffff00u, 0, dns1, dns2, mtu};
    while (!(address & ~l.mask) || (address | l.mask) == 0xffffffffu) l.mask <<= 1;
    l.router = (address & l.mask) | 1;
    if (l.router == address) ++l.router;
    return l;
}
static inline uint32_t pong_cell_arp(const struct PongCellLink *l, const uint8_t *frame, uint32_t n, uint8_t *out) {
    const uint8_t *arp = frame + 14;
    /* A request, not for our own address, and from it or from none (a probe): an earlier session's lease is not confirmed. */
    if (n < 42 || pong_be32(arp) != 0x00010800 || pong_be32(arp + 4) != 0x06040001 || pong_be32(arp + 24) == l->address ||
        (pong_be32(arp + 14) != l->address && pong_be32(arp + 14))) return 0;
    memcpy(out, frame + 6, 6); memcpy(out + 6, pong_cell_router, 6); pong_put_be16(out + 12, 0x0806);
    pong_put_be32(out + 14, 0x00010800); pong_put_be32(out + 18, 0x06040002);
    memcpy(out + 22, pong_cell_router, 6); memcpy(out + 28, arp + 24, 4); memcpy(out + 32, arp + 8, 10);
    return 42;
}
static inline uint8_t *pong_cell_option(uint8_t *o, uint8_t code, uint32_t value) {
    o[0] = code; o[1] = 4; pong_put_be32(o + 2, value);
    return o + 6;
}
/* An offer for a discover, an acknowledgement or a refusal for a request; 0 for the rest. bootp: n bytes, at least 240. */
static inline uint32_t pong_cell_dhcp(const struct PongCellLink *l, const uint8_t *bootp, uint32_t n, uint8_t *out) {
    uint8_t *ip = out + 14, *udp = ip + 20, *b = udp + 8, *o = b + 240;
    uint32_t type = 0, wanted = pong_be32(bootp + 12), sum = 0;  /* a renewal names its address there */
    if (bootp[0] != 1 || bootp[1] != 1 || bootp[2] != 6 || pong_be32(bootp + 236) != 0x63825363) return 0;
    for (uint32_t at = 240; at < n && bootp[at] != 255;) {
        if (!bootp[at]) { ++at; continue; }
        if (n - at < 2 || n - at - 2 < bootp[at + 1]) return 0;
        if (bootp[at] == 53 && bootp[at + 1] == 1) type = bootp[at + 2];
        if (bootp[at] == 50 && bootp[at + 1] == 4) wanted = pong_be32(bootp + at + 2);
        at += 2u + bootp[at + 1];
    }
    if (type != 1 && type != 3) return 0;
    const uint8_t kind = type == 1 ? 2 : wanted && wanted != l->address ? 6 : 5;
    memset(out, 0, PongCellReply);
    b[0] = 2; b[1] = 1; b[2] = 6;
    memcpy(b + 4, bootp + 4, 4); memcpy(b + 10, bootp + 10, 2); memcpy(b + 28, bootp + 28, 16);
    pong_put_be32(b + 236, 0x63825363);
    o[0] = 53; o[1] = 1; o[2] = kind;
    o = pong_cell_option(o + 3, 54, l->router);
    if (kind != 6) {
        pong_put_be32(b + 16, l->address); pong_put_be32(b + 20, l->router);
        o = pong_cell_option(o, 51, 86400);
        o = pong_cell_option(o, 1, l->mask);
        o = pong_cell_option(o, 3, l->router);
        if (l->dns1 || l->dns2) {
            o = pong_cell_option(o, 6, l->dns1 ? l->dns1 : l->dns2);
            if (l->dns1 && l->dns2) { o[-5] = 8; pong_put_be32(o, l->dns2); o += 4; }
        }
        o[0] = 26; o[1] = 2; pong_put_be16(o + 2, l->mtu); o += 4;
    }
    *o++ = 255;
    const uint32_t size = o - b < 300 ? 300 : (uint32_t)(o - b);  /* the traditional minimum */
    pong_put_be16(udp, 67); pong_put_be16(udp + 2, 68); pong_put_be16(udp + 4, 8 + size);
    ip[0] = 0x45; pong_put_be16(ip + 2, 28 + size); ip[8] = 64; ip[9] = 17;
    pong_put_be32(ip + 12, l->router); pong_put_be32(ip + 16, 0xffffffffu);
    for (unsigned i = 0; i < 20; i += 2) sum += pong_be16(ip + i);
    sum = (sum & 0xffff) + (sum >> 16);
    pong_put_be16(ip + 10, ~(sum + (sum >> 16)));
    memcpy(out, bootp + 28, 6); memcpy(out + 6, pong_cell_router, 6); pong_put_be16(out + 12, 0x0800);
    return 42 + size;
}
/* The limit of pong_cell_mb (0: none) is used up. A MB is a million bytes, as on the bill. */
static inline bool pong_cell_spent(uint64_t bytes, uint32_t mb) { return mb && bytes >= mb * 1000000ull; }
/* For the counters: a DHCP client's frame, whether it is answered or not. */
static inline bool pong_cell_asks_dhcp(const uint8_t *frame, uint32_t n) {
    return n >= 38 && pong_be16(frame + 12) == 0x0800 && frame[14] == 0x45 && frame[23] == 17 && pong_be16(frame + 36) == 67;
}
/* A frame iOS sends. PongCellAnswer: *bytes of `reply` (PongCellReply of room) go back to it. PongCellForward: *bytes at frame + 14 are for
 * the modem. */
static inline enum PongCellVerdict pong_cell_frame(const struct PongCellLink *l, const uint8_t *frame, uint32_t n, uint8_t *reply, uint32_t *bytes) {
    const uint8_t *ip = frame + 14;
    if (n < 14 || !l->address) return PongCellDrop;
    if (pong_be16(frame + 12) == 0x0806) return (*bytes = pong_cell_arp(l, frame, n, reply)) ? PongCellAnswer : PongCellDrop;
    if (pong_be16(frame + 12) != 0x0800 || n < 34 || ip[0] >> 4 != 4) return PongCellDrop;
    const uint32_t header = (ip[0] & 15) * 4u, total = pong_be16(ip + 2), to = pong_be32(ip + 16);
    if (header < 20 || total < header || total > n - 14 || total > l->mtu) return PongCellDrop;
    if (ip[9] == 17 && !(pong_be16(ip + 6) & 0x3fff) && total >= header + 8 + 240 && (to == 0xffffffffu || to == l->router) &&
        pong_be32(ip + header) == (68u << 16 | 67))
        return (*bytes = pong_cell_dhcp(l, ip + header + 8, total - header - 8, reply)) ? PongCellAnswer : PongCellDrop;
    /* Broadcast and multicast are for a local network; the modem would carry them out. */
    if (memcmp(frame, pong_cell_router, 6) || to >> 28 == 14 || to == 0xffffffffu || to == (l->address | ~l->mask)) return PongCellDrop;
    *bytes = total;
    return PongCellForward;
}
#endif
