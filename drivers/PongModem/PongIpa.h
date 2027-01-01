/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPA (the packet engine between the modem and us), version 5.1 with GSI 3.0: addresses, memory layout, endpoint registers and QMAP
 * framing. Values from UniXNU_marble's MarbleWan.h and MarbleModem.cpp (SM7475, the same IPA 5.1); the addresses are pong's, compared
 * with its FDT in tests/test_pong_modem.py. ipa/ holds that port's headers unchanged, and coachz_ipa_qmi.h of QcomSdx70Baseband
 * (BSD-2-Clause, its notice inside). No hardware access here. */
#ifndef PONG_IPA_H
#define PONG_IPA_H
#include <stdbool.h>
#include <string.h>
#include "ipa/MarbleGsi.h"
#include "ipa/MarbleIpaPublish.h"
#include "ipa/MarbleIpaNotify.h"
#include "ipa/MarbleIpaConfig.h"
#include "ipa/MarbleIpaRule.h"
#include "ipa/MarbleIpaQmi.h"
#include "ipa/MarbleIpaSram.h"
#include "ipa/MarbleIpaStats.h"

#define PONG_IPA_CONFIG 0x03f40000u         /* ipa-base + qcom,ipa-cfg-offset */
#define PONG_IPA_CONFIG_BYTES 0x15000u      /* registers, then its memory at 0x10000 */
#define PONG_IPA_GSI 0x03e04000u            /* gsi-base */
#define PONG_IPA_GSI_BYTES 0x26000u
#define PONG_IPA_FIRMWARE 0x8b910000u       /* memory-regions: ipa_gsi_region */
#define PONG_IPA_FIRMWARE_BYTES 0xa000u
#define PONG_IPA_METADATA 0x8b900000u       /* ipa_fw_region, idle: the firmware's metadata for TrustZone */
#define PONG_IPA_METADATA_BYTES 0x10000u
#define PONG_IPA_PAS 15u                    /* pas-ids */
#define PONG_IPA_STREAM 0x5c0u              /* ipa_smmu_ap iommus */
#define PONG_IPA_IOVA 0x20000000u           /* qcom,ipa-dma-addr-pool */
#define PONG_IPA_IMEM 0x146a8000u           /* qcom,additional-mapping */
#define PONG_IPA_IMEM_BYTES 0x2000u
#define PONG_IPA_SMEM_ITEM 497u
#define PONG_IPA_SMEM_BYTES 0x9000u         /* qcom,ipa-q6-smem-size */
#define PONG_IPA_VERSION 0x10141024u        /* what its first register reads on IPA 5.1 */

/* The arena: 0 the four pipes' rings (8 KiB each), 0x8000 commands, 0x9000 zeroes, 0xa000 tables, 0xb000 pointers, 0xc000 the modem's
 * filter rules, then packets. A receive slot holds what one 16-bit descriptor can carry, and a guard byte after it. */
enum { PongIpaTxSlots = 32, PongIpaRxSlots = 16, PongIpaTxAt = 0x10000, PongIpaRxAt = 0x20000, PongIpaTxSlot = 2048, PongIpaRxSlot = 65536,
       PongIpaRxBytes = 65535, PongIpaGuard = 0xa5, PongIpaArena = PongIpaRxAt + PongIpaRxSlots * PongIpaRxSlot, PongIpaMtu = 1500 };
typedef char pong_ipa_layout[PongIpaTxAt + PongIpaTxSlots * PongIpaTxSlot <= PongIpaRxAt ? 1 : -1];
struct PongIpaRegister { uint16_t offset; uint32_t value; };
/* Endpoint registers: our sending pipe (QMAP header, metadata in it, straight to the modem's rules) and our receiving one. */
static const struct PongIpaRegister pong_ipa_tx[] = {{8, 0}, {12, 0}, {16, 0x44}, {20, 1}, {32, 0}, {36, 0}, {52, 0}, {56, 0}, {60, 4}, {64, 0}};
static const struct PongIpaRegister pong_ipa_rx[] = {{8, 0}, {16, 0x2800c4}, {20, 0xb}, {24, 0xff000000}, {36, 0}, {44, 0}, {56, 0}, {64, 0},
    /* a receiver that does not keep up loses packets after 31 ms instead of holding up every pipe */
    {0x2c, 0}, {0x30, 1u << 8 | 31}, {0x2c, 1}, {0x2c, 1}};
enum { PongIpaTimestamp = 14 | 1 << 7 | 14 << 8 | 24 << 16, PongIpaGranularity = 3 | 4 << 3 | 5 << 6 | 5 << 9 };
/* ipa_utils.c, IPA 5.1 without an APQ: how the groups share the engine's resources. */
static const uint32_t pong_ipa_source[5][3] = {{0x0c07, 0, 0x3f003f01}, {0x1515, 0, 0x0a0a}, {0x2121, 0, 0x1414}, {0x3f00, 0x3f003f00, 0x3f003f01}, {0x2626, 0, 0x1010}};
static const uint32_t pong_ipa_destination[3][4] = {{0x05050606, 0, 0, 0x2727}, {0x03000300, 0, 0, 0}, {0x3f003f00, 0, 0, 0}};

static inline uint32_t pong_ipa_ring(uint32_t base, uint64_t n) { return base + 16 * (uint32_t)(n % 256); }
/* The event of transfer n of a pipe: its own descriptor, done, on its channel. */
static inline bool pong_ipa_done(const struct MarbleGsiRing *r, const uint32_t event[4], uint64_t n) {
    return event[0] == pong_ipa_ring(r->transfer[2], n) && !event[1] && event[2] >> 24 == 2 && event[3] >> 24 == r->channel;
}

/* A packet that did not fit its slot (3) or its block (4): the ring goes on, only that packet is lost. */
static inline bool pong_ipa_cut(const struct MarbleGsiRing *r, const uint32_t event[4], uint64_t n) {
    const uint32_t code = event[2] >> 24, whole[4] = {event[0], event[1], (event[2] & 0xffffffu) | 2u << 24, event[3]};
    return !r->tx && (code == 3 || code == 4) && pong_ipa_done(r, whole, n);
}

/* ---- packets ---- */
/* 4 for a whole IPv4 packet of exactly n bytes, 6 for IPv6, 0 for anything else. */
static inline unsigned pong_ip_family(const uint8_t *ip, uint32_t n) {
    if (n < 20 || n > PongIpaMtu) return 0;
    if (ip[0] >> 4 == 4) return (ip[0] & 15) >= 5 && (ip[0] & 15) * 4u <= n && ((uint32_t)ip[2] << 8 | ip[3]) == n ? 4 : 0;
    return ip[0] >> 4 == 6 && n >= 40 && ((uint32_t)ip[4] << 8 | ip[5]) + 40 == n ? 6 : 0;
}
/* The header in front of a packet to the modem. */
static inline void pong_qmap_header(uint8_t out[4], uint8_t mux, uint32_t n) { out[0] = 0; out[1] = mux; out[2] = (uint8_t)(n >> 8); out[3] = (uint8_t)n; }
/* The next packet of one transfer at *at: 1 found, 0 the end, -1 malformed. mux 0: the modem's own command, not a packet. */
static inline int pong_qmap_next(const uint8_t *p, uint32_t n, uint32_t *at, uint8_t *mux, const uint8_t **ip, uint32_t *bytes) {
    if (*at == n) return 0;
    if (*at > n || n - *at < 4) return -1;
    const uint8_t *h = p + *at;
    const uint32_t size = (uint32_t)h[2] << 8 | h[3], pad = h[0] & 0x3f;
    if (!size || size > n - *at - 4 || pad >= size || h[0] & 0x40) return -1;
    *at += 4 + size;
    *mux = h[0] & 0x80 ? 0 : h[1];
    *ip = h + 4; *bytes = size - pad;
    return 1;
}
#endif
