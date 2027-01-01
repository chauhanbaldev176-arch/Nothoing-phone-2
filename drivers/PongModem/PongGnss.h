/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The modem's GPS receiver through QMI LOC (service 16): a session while somebody wants one, and its last position report. Message numbers,
 * TLVs and the order of the requests as in xiongnemo/hakios-alioth27's drivers/board/loc.c (MIT), after Qualcomm's location_service_v02.h.
 * No transport, no clock and no log here: host-tested (tests/test_pong_gnss.c). Every answer is untrusted.
 * Where the phone is stays in `fix`: it goes to iOS's own GPS program through one sysctl and is never logged or shown. */
#ifndef PONG_GNSS_H
#define PONG_GNSS_H
#include <stdbool.h>
#include <string.h>
#include "ipa/coachz_ipa_qmi.h"
#include "PongModemClients.h"

enum { PongLoc = 16, PongGnssAlt = 1, PongGnssVacc = 2, PongGnssSpeed = 4, PongGnssCourse = 8, PongGnssUtc = 16 };
enum { PongGnssXtraServers = 3, PongGnssXtraUrl = 128, PongGnssXtraMaxPart = 1024, PongGnssXtraMaxFile = 409600 };
/* kern.pong_gnss. The kernel has no floating point: the numbers are their IEEE bits as the modem sent them. The reader is tools/gnss/gnss_device.cpp. */
struct PongGnssFix {
    uint32_t version, valid;                    /* 2; 1 when satellites gave this position */
    uint64_t lat, lon;                          /* doubles, degrees */
    uint32_t alt, hacc, vacc, speed, course;    /* floats: metres, m/s, degrees */
    uint32_t has;                               /* PongGnss*: which of them are there */
    int64_t utc_ms;
    uint32_t satellites, status;                /* used in the fix; 0 done, 1 still converging */
};
/* kern.pong_gnss_hint: a rough position (kind 1) or the time (kind 2), which shorten the search for satellites. */
struct PongGnssHint { uint32_t version, kind; uint64_t lat, lon; uint32_t hacc, unc_ms; int64_t utc_ms; uint32_t source, zero; };
/* kern.pong_gnss_hint read: XTRA predicted-orbit validity, limits, servers and upload counters (matches loc.c version 1). */
struct PongGnssXtraInfo {
    uint32_t version;
    int32_t validity_status;
    uint64_t valid_from;
    uint32_t valid_hours;
    uint32_t max_file;
    uint32_t max_part;
    uint32_t servers;
    char server[PongGnssXtraServers][PongGnssXtraUrl];
    uint32_t requests;
    int32_t part_status;
    uint32_t part_number;
    uint32_t parts_taken;
    uint32_t refused;
    int32_t refused_error;
};
/* kern.pong_gnss_hint write > 48 bytes: 12-byte header (version=1, kind=3, bytes) followed by Qualcomm XTRA bytes. */
struct PongGnssXtraHeader { uint32_t version, kind, bytes; };
struct PongGnss {
    int (*send)(void *context, uint32_t service, struct PongCellPeer peer, const uint8_t *data, uint32_t n);
    void *context;
    struct PongCellPeer peer;
    bool running;
    uint8_t step;                               /* requests of the start already sent */
    uint16_t txn;
    bool hold;                                  /* on, or still on after iOS let go */
    bool refused;                               /* the last start was answered with an error */
    bool lock_retried;                          /* 0x3a retried with NFW TLV 0x11 */
    bool lock_refused;                          /* 0x3a answered with error, retry once */
    bool xtra_queried;                          /* 0x37 + 0x36 sent for this peer */
    uint8_t xtra_query_step;                    /* 0 none, 1 sent 0x37, 2 sent 0x36 */
    uint32_t since, seen, wanted;               /* when it last started or reported, `reports` then, and when it was last wanted */
    struct PongGnssFix fix;
    struct PongGnssXtraInfo xtra;
    /* Active XTRA upload state (one part at a time, guarded by xtra_answers + part_number). */
    const uint8_t *xtra_buf;
    uint32_t xtra_total, xtra_part_size;
    uint16_t xtra_parts, xtra_next;             /* 1-based next part to send; 0 = idle */
    uint32_t xtra_answers, xtra_wait_answers, xtra_refused_before, xtra_sent_ms;
    bool xtra_done, xtra_use_legacy;
    /* for the console: counts only */
    uint32_t reports, fixes, sky, heard, tracked, engine, error, technology, restarts;
    int32_t mode_status, pos_status, time_status, lock_status;
};

static inline void pong_gnss_request(struct PongGnss *g, uint16_t message, struct ci_buf *body) {
    uint8_t out[160];
    struct ci_buf b = {out, sizeof out, 0, 0};
    if (!++g->txn) g->txn = 1;
    ci_header(&b, CI_QMI_REQUEST, g->txn, message);
    ci_put(&b, body->p, body->len);
    const uint32_t n = body->overflow ? 0 : (uint32_t)ci_finish(&b);
    if (n) g->send(g->context, PongLoc, g->peer, out, n);
}
static inline void pong_gnss_request_large(struct PongGnss *g, uint16_t message, const uint8_t *body, uint32_t body_len) {
    uint8_t out[1088];
    struct ci_buf b = {out, sizeof out, 0, 0};
    if (body_len > sizeof out - 7) return;
    if (!++g->txn) g->txn = 1;
    ci_header(&b, CI_QMI_REQUEST, g->txn, message);
    ci_put(&b, body, body_len);
    const uint32_t n = (uint32_t)ci_finish(&b);
    if (n) g->send(g->context, PongLoc, g->peer, out, n);
}
static inline void pong_gnss_u16(struct ci_buf *b, uint8_t type, uint16_t v) {
    ci_u8(b, type); ci_u16(b, 2); ci_u16(b, v);
}
static inline void pong_gnss_u64(struct ci_buf *b, uint8_t type, uint64_t v) {
    ci_u8(b, type); ci_u16(b, 8); ci_u32(b, (uint32_t)v); ci_u32(b, (uint32_t)(v >> 32));
}
static inline void pong_gnss_xtra_reset_info(struct PongGnss *g) {
    memset(&g->xtra, 0, sizeof g->xtra);
    g->xtra.version = 1;
    g->xtra.validity_status = -1;
    g->xtra.part_status = -1;
    g->mode_status = g->pos_status = g->time_status = g->lock_status = -1;
}
/* Server List TLV: u8 count, then (u8 len, char[len]) entries. Rejects whole list if truncated. */
static inline void pong_gnss_xtra_servers(struct PongGnssXtraInfo *x, const uint8_t *value, uint16_t size) {
    char server[PongGnssXtraServers][PongGnssXtraUrl];
    uint32_t at = 1, kept = 0;
    if (size < 1) return;
    const uint32_t count = value[0];
    for (uint32_t i = 0; i < count; ++i) {
        if (at >= size) return;
        const uint32_t len = value[at];
        if (at + 1 + len > size) return;
        if (len && len < PongGnssXtraUrl && kept < PongGnssXtraServers) {
            memcpy(server[kept], value + at + 1, len);
            server[kept][len] = 0;
            kept++;
        }
        at += 1 + len;
    }
    if (kept) {
        memcpy(x->server, server, sizeof(server[0]) * kept);
        for (uint32_t i = kept; i < PongGnssXtraServers; ++i) x->server[i][0] = 0;
        x->servers = kept;
    }
}
static inline void pong_gnss_xtra_query(struct PongGnss *g, bool source) {
    uint8_t space[8];
    struct ci_buf b = {space, sizeof space, 0, 0};
    if (!g->peer.port) return;
    pong_gnss_request(g, source ? 0x36 : 0x37, &b);
}
static inline bool pong_gnss_xtra_part(struct PongGnss *g, uint32_t total, uint16_t parts, uint16_t part, const uint8_t *bytes, uint16_t size) {
    uint8_t body[32 + PongGnssXtraMaxPart];
    struct ci_buf b = {body, sizeof body, 0, 0};
    if (!g->peer.port || !bytes || !size || size > PongGnssXtraMaxPart || !part || part > parts) return false;
    ci_tlv_u32(&b, 0x01, total);
    pong_gnss_u16(&b, 0x02, parts);
    pong_gnss_u16(&b, 0x03, part);
    ci_u8(&b, 0x04); ci_u16(&b, (uint16_t)(size + 2)); ci_u16(&b, size); ci_put(&b, bytes, size);
    if (!g->xtra_use_legacy) ci_tlv_u32(&b, 0x10, 0);
    if (b.overflow) return false;
    pong_gnss_request_large(g, g->xtra_use_legacy ? 0x35 : 0xa7, body, (uint32_t)b.len);
    return true;
}
static inline void pong_gnss_xtra_abort(struct PongGnss *g) {
    g->xtra_buf = NULL;
    g->xtra_total = 0;
    g->xtra_part_size = 0;
    g->xtra_parts = 0;
    g->xtra_next = 0;
    g->xtra_done = true;
}
static inline bool pong_gnss_xtra_start(struct PongGnss *g, const uint8_t *bytes, uint32_t total, uint32_t ms) {
    if (!g->peer.port || !bytes || !total || total > PongGnssXtraMaxFile) return false;
    uint32_t part = g->xtra.max_part && g->xtra.max_part < PongGnssXtraMaxPart ? g->xtra.max_part : PongGnssXtraMaxPart;
    uint32_t parts = (total + part - 1) / part;
    if (!parts || parts > 0xffffu) return false;
    g->xtra_buf = bytes;
    g->xtra_total = total;
    g->xtra_part_size = part;
    g->xtra_parts = (uint16_t)parts;
    g->xtra_next = 1;
    g->xtra_done = false;
    g->xtra_wait_answers = g->xtra_answers;
    g->xtra_refused_before = g->xtra.refused;
    g->xtra.part_status = -1;
    g->xtra.part_number = 0;
    g->xtra_sent_ms = ms;
    return true;
}
/* Drive one part at a time. Returns true when caller should free the buffer passed to pong_gnss_xtra_start. */
static inline bool pong_gnss_xtra_poll(struct PongGnss *g, uint32_t ms) {
    if (!g->xtra_buf) return g->xtra_done;
    if (!g->peer.port) { pong_gnss_xtra_abort(g); return true; }
    if (g->xtra.refused != g->xtra_refused_before) {
        /* NamiOS fallback: if LOC_INJECT_XTRA_DATA (0xa7) fails part 1 with 0x29/0x5e, retry with legacy 0x35. */
        if (!g->xtra_use_legacy && g->xtra_next == 2 &&
            (g->xtra.refused_error == 0x29 || g->xtra.refused_error == 0x5e)) {
            g->xtra_use_legacy = true;
            g->xtra_next = 1;
            g->xtra_wait_answers = g->xtra_answers;
            g->xtra_refused_before = g->xtra.refused;
            return false;
        }
        pong_gnss_xtra_abort(g);
        return true;
    }
    if (g->xtra_next == 1 && g->xtra_answers == g->xtra_wait_answers) {
        const uint16_t sz = (uint16_t)(g->xtra_total < g->xtra_part_size ? g->xtra_total : g->xtra_part_size);
        g->xtra_wait_answers = g->xtra_answers;
        g->xtra_sent_ms = ms;
        if (!pong_gnss_xtra_part(g, g->xtra_total, g->xtra_parts, 1, g->xtra_buf, sz)) { pong_gnss_xtra_abort(g); return true; }
        g->xtra_next = 2;
        return false;
    }
    if (g->xtra_answers != g->xtra_wait_answers && g->xtra.part_number == (uint32_t)(g->xtra_next - 1)) {
        if (g->xtra.part_status != 0) { pong_gnss_xtra_abort(g); return true; }
        if (g->xtra_next > g->xtra_parts) {
            pong_gnss_xtra_abort(g);
            g->xtra_queried = false; g->xtra_query_step = 0;  /* refresh validity after upload */
            return true;
        }
        const uint32_t off = (uint32_t)(g->xtra_next - 1) * g->xtra_part_size;
        const uint32_t rem = g->xtra_total - off;
        const uint16_t sz = (uint16_t)(rem < g->xtra_part_size ? rem : g->xtra_part_size);
        g->xtra_wait_answers = g->xtra_answers;
        g->xtra_sent_ms = ms;
        if (!pong_gnss_xtra_part(g, g->xtra_total, g->xtra_parts, g->xtra_next, g->xtra_buf + off, sz)) { pong_gnss_xtra_abort(g); return true; }
        g->xtra_next++;
        return false;
    }
    if (ms - g->xtra_sent_ms > 5000u) { pong_gnss_xtra_abort(g); return true; }
    return false;
}
/* Has its reader gone? Milliseconds that wrap; `asked` comes from another thread and may be newer than `now`, which is not 49 days old (calls-29). */
static inline bool pong_gnss_stale(uint32_t now, uint32_t asked) { return (int32_t)(now - asked) > 15000; }
/* Called every turn of the modem's loop. One request a turn. Starts with the modem and lingers (180 s screen on, 60 s screen off). */
static inline void pong_gnss_poll_ex(struct PongGnss *g, struct PongCellPeer now, bool want, uint32_t ms, uint32_t linger_ms) {
    uint8_t space[96];
    struct ci_buf b = {space, sizeof space, 0, 0};
    if (now.port != g->peer.port || now.node != g->peer.node) {  /* the service came, went or moved: from the start again */
        g->peer = now; g->running = false; g->step = 0;
        g->lock_retried = g->lock_refused = false;
        g->xtra_queried = false; g->xtra_query_step = 0;
        if (g->xtra_buf) pong_gnss_xtra_abort(g);
        pong_gnss_xtra_reset_info(g);
        g->hold = true; g->wanted = ms;                      /* on with the modem, not only when iOS asks: as in ios-hyper's mpss.c */
        memset(&g->fix, 0, sizeof g->fix);
    }
    if (!g->peer.port) return;
    /* iOS stops and starts again within milliseconds, and the modem refuses a start while it is still stopping (0x22, error 3): then no
     * report came for the rest of the run (calls-34). Stay on over quick stop/start and restart when refused or silent. */
    if (want) { g->hold = true; g->wanted = ms; }
    else if (g->hold && ms - g->wanted < linger_ms) want = true;
    else g->hold = false;
    if (g->seen != g->reports) { g->seen = g->reports; g->since = ms; }
    if (want && g->running && ms - g->since > (g->refused ? 2000u : 10000u)) { g->restarts++; g->since = ms; want = false; }
    if (!want) {
        if (g->step) { ci_tlv_u8(&b, 1, 1); pong_gnss_request(g, 0x23, &b); }   /* Stop, session 1 */
        g->running = false; g->step = 0; g->lock_refused = false;
        memset(&g->fix, 0, sizeof g->fix);
        return;
    }
    if (g->restarts && !g->step && ms - g->since < 2000) return;             /* time to stop */
    if (g->lock_refused && !g->lock_retried && g->step == 3) {
        /* Retry Set Engine Lock once with NFW client mask (as ios-hyper mpss.c). */
        ci_tlv_u32(&b, 1, 3); ci_tlv_u32(&b, 0x10, 3); pong_gnss_u64(&b, 0x11, 2);
        pong_gnss_request(g, 0x3a, &b);
        g->lock_refused = false; g->lock_retried = true;
        return;
    }
    switch (g->step) {
    /* Sequence matches ios-hyper mpss.c + HackiOS-darwin loc.c:
     * 0x20 Inform Client Revision -> 0x21 Register Events (incl. XTRA_REQUEST + "MHAL") -> 0x3a Set Engine Lock -> 0x4a Standalone -> 0x22 Start. */
    case 0:  /* Inform Client Revision: 2 (ios-hyper mpss.c) */
        ci_tlv_u32(&b, 1, 2);
        pong_gnss_request(g, 0x20, &b);
        break;
    case 1:  /* Register Events: pos, sv, inject_time (0x10), xtra_req (0x20), inject_pos (0x40), engine, session; client "MHAL", type 1, NI notices off */
        pong_gnss_u64(&b, 1, 1 | 2 | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8));
        ci_u8(&b, 0x10); ci_u16(&b, 4); ci_u32(&b, 0x4c41484du);
        ci_tlv_u32(&b, 0x11, 1); ci_tlv_u8(&b, 0x12, 0);
        pong_gnss_request(g, 0x21, &b);
        break;
    case 2:  /* Set Engine Lock (0x3a, NOT 0x3e which is SET_NMEA_TYPES!): MT locked, MI open, all subs */
        ci_tlv_u32(&b, 1, 3); ci_tlv_u32(&b, 0x10, 3);
        pong_gnss_request(g, 0x3a, &b);
        break;
    case 3:  /* Set Operation Mode: standalone (4), as HackiOS-darwin/alioth27 */
        ci_tlv_u32(&b, 1, 4);
        pong_gnss_request(g, 0x4a, &b);
        break;
    case 4:  /* Start: session 1, periodic, high accuracy, intermediate on, 1000 ms, preferred_alt=2, share_pos=1 (NamiOS) */
        ci_tlv_u8(&b, 1, 1); ci_tlv_u32(&b, 0x10, 1); ci_tlv_u32(&b, 0x11, 3); ci_tlv_u32(&b, 0x12, 1); ci_tlv_u32(&b, 0x13, 1000);
        ci_tlv_u32(&b, 0x15, 2); ci_tlv_u8(&b, 0x18, 1);
        pong_gnss_request(g, 0x22, &b);
        g->running = true; g->refused = false; g->since = ms;
        break;
    default:
        /* Once running, query XTRA validity (0x37) then source (0x36) once per peer (or after upload). */
        if (!g->xtra_queried) {
            if (g->xtra_query_step == 0) { pong_gnss_xtra_query(g, false); g->xtra_query_step = 1; }
            else { pong_gnss_xtra_query(g, true); g->xtra_query_step = 2; g->xtra_queried = true; }
        }
        return;
    }
    g->step++;
}
static inline void pong_gnss_poll(struct PongGnss *g, struct PongCellPeer now, bool want, uint32_t ms) {
    pong_gnss_poll_ex(g, now, want, ms, 180000);
}
static inline bool pong_gnss_hint(struct PongGnss *g, const struct PongGnssHint *h) {
    uint8_t space[96];
    struct ci_buf b = {space, sizeof space, 0, 0};
    if (!g->peer.port || h->version != 1) return false;
    if (h->kind == 2) { pong_gnss_u64(&b, 1, (uint64_t)h->utc_ms); ci_tlv_u32(&b, 2, h->unc_ms); pong_gnss_request(g, 0x38, &b); return true; }
    if (h->kind != 1) return false;
    pong_gnss_u64(&b, 0x10, h->lat); pong_gnss_u64(&b, 0x11, h->lon);
    ci_tlv_u32(&b, 0x12, h->hacc); ci_tlv_u8(&b, 0x13, 68);
    if (h->utc_ms > 0) pong_gnss_u64(&b, 0x1b, (uint64_t)h->utc_ms);
    ci_tlv_u32(&b, 0x1d, h->source);
    pong_gnss_request(g, 0x39, &b);
    return true;
}

static inline uint64_t pong_gnss_le64(const uint8_t *p) { return ci_le32(p) | (uint64_t)ci_le32(p + 4) << 32; }
/* One message from the service. True when `fix` changed. */
static inline bool pong_gnss_input(struct PongGnss *g, struct PongCellPeer from, const uint8_t *data, uint32_t n) {
    struct ci_msg m;
    const uint8_t *p;
    if (from.port != g->peer.port || from.node != g->peer.node || !pong_qmi_whole(data, n, &m)) return false;
    if (m.type == CI_QMI_RESPONSE) {
        if ((p = pong_qmi_field(&m, 2, 4)) && (ci_le32(p) & 0xffff)) {
            g->error = (uint32_t)m.id << 16 | ci_le32(p) >> 16;
            if (m.id == 0x22) g->refused = true;
            if (m.id == 0x3a) g->lock_refused = true;
            if (m.id == 0xa7 || m.id == 0x35) {
                g->xtra.refused++;
                g->xtra.refused_error = (int32_t)(ci_le32(p) >> 16);
            }
        }
        return false;
    }
    if (m.type != CI_QMI_INDICATION) return false;
    if (m.id == 0x2b) { if ((p = pong_qmi_field(&m, 1, 4))) g->engine = ci_le32(p); return false; }
    if (m.id == 0x4a || m.id == 0x38 || m.id == 0x39 || m.id == 0x3a) {
        if ((p = pong_qmi_field(&m, 1, 4))) {
            const int32_t st = (int32_t)ci_le32(p);
            if (m.id == 0x4a) g->mode_status = st;
            else if (m.id == 0x38) g->time_status = st;
            else if (m.id == 0x39) g->pos_status = st;
            else g->lock_status = st;
        }
        return false;
    }
    if (m.id == 0x37) {
        if ((p = pong_qmi_field(&m, 1, 4))) g->xtra.validity_status = (int32_t)ci_le32(p);
        if ((p = pong_qmi_field(&m, 0x10, 10))) {
            g->xtra.valid_from = pong_gnss_le64(p);
            g->xtra.valid_hours = (uint32_t)(p[8] | (uint32_t)p[9] << 8);
        }
        return false;
    }
    if (m.id == 0x36) {
        uint16_t size = 0;
        if ((p = pong_qmi_field(&m, 0x10, 8))) {
            g->xtra.max_file = ci_le32(p);
            g->xtra.max_part = ci_le32(p + 4);
        }
        if ((p = ci_find(&m, 0x11, &size))) pong_gnss_xtra_servers(&g->xtra, p, size);
        return false;
    }
    if (m.id == 0x29) {
        uint16_t size = 0;
        if ((p = pong_qmi_field(&m, 1, 8))) {
            g->xtra.max_file = ci_le32(p);
            g->xtra.max_part = ci_le32(p + 4);
        }
        if ((p = ci_find(&m, 0x10, &size))) pong_gnss_xtra_servers(&g->xtra, p, size);
        g->xtra.requests++;
        return false;
    }
    if (m.id == 0xa7 || m.id == 0x35) {
        if ((p = pong_qmi_field(&m, 1, 4))) g->xtra.part_status = (int32_t)ci_le32(p);
        if ((p = pong_qmi_field(&m, 0x10, 2))) g->xtra.part_number = (uint32_t)(p[0] | (uint32_t)p[1] << 8);
        g->xtra_answers++;
        if (g->xtra.part_status == 0) g->xtra.parts_taken++;
        return false;
    }
    if (m.id == 0x25) {  /* satellites: prefer expanded TLV 0x11 (29 B/entry) before legacy TLV 0x10 (28 B/entry) (NamiOS) */
        uint16_t size = 0;
        uint32_t stride = 29;
        p = ci_find(&m, 0x11, &size);
        if (!p || !size || size != 1 + 29 * (uint32_t)p[0]) {
            stride = 28;
            p = ci_find(&m, 0x10, &size);
            if (!p || !size || size != 1 + 28 * (uint32_t)p[0]) return false;
        }
        g->sky++; g->heard = g->tracked = 0;
        for (uint32_t i = 0; i < p[0]; ++i) {
            const uint8_t *s = p + 1 + stride * i;
            const uint32_t strength = ci_le32(s + 24);
            if ((ci_le32(s) & 0x80) && strength && !(strength >> 31)) g->heard++;
            if ((ci_le32(s) & 8) && ci_le32(s + 11) == 3) g->tracked++;
        }
        return false;
    }
    if (m.id != 0x24 || !g->running) return false;
    /* A report stands alone: nothing of the last one is carried over. */
    struct PongGnssFix f;
    memset(&f, 0, sizeof f);
    f.version = 2;
    uint32_t technology = 0;
    bool whole = true;
    if ((p = pong_qmi_field(&m, 1, 4))) f.status = ci_le32(p); else whole = false;
    if ((p = pong_qmi_field(&m, 0x10, 8))) f.lat = pong_gnss_le64(p); else whole = false;
    if ((p = pong_qmi_field(&m, 0x11, 8))) f.lon = pong_gnss_le64(p); else whole = false;
    if ((p = pong_qmi_field(&m, 0x12, 4))) f.hacc = ci_le32(p); else whole = false;
    if ((p = pong_qmi_field(&m, 0x1a, 4))) { f.alt = ci_le32(p); f.has |= PongGnssAlt; }
    if ((p = pong_qmi_field(&m, 0x1c, 4))) { f.vacc = ci_le32(p); f.has |= PongGnssVacc; }
    if ((p = pong_qmi_field(&m, 0x18, 4))) { f.speed = ci_le32(p); f.has |= PongGnssSpeed; }
    if ((p = pong_qmi_field(&m, 0x20, 4))) { f.course = ci_le32(p); f.has |= PongGnssCourse; }
    if ((p = pong_qmi_field(&m, 0x25, 8))) { f.utc_ms = (int64_t)pong_gnss_le64(p); f.has |= PongGnssUtc; }
    if ((p = pong_qmi_field(&m, 0x23, 4))) technology = ci_le32(p);
    uint16_t size = 0;
    if ((p = ci_find(&m, 0x2c, &size)) && size) f.satellites = p[0];
    /* Only what satellites took part in: before that, reports repeat the rough position the receiver was given. */
    const bool accuracy = f.hacc && !(f.hacc >> 31) && (f.hacc & 0x7f800000u) != 0x7f800000u;
    f.valid = whole && accuracy && (technology & 1) && f.status <= 1;
    g->technology = technology;
    g->reports++; g->fixes += f.valid;
    g->fix = f;
    return true;
}
#endif
