/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Two services Android runs for the modem, from RAM and read only: the service locator (which protection domain offers a service) and
 * its files (TFTP over QRTR; the carrier configurations in modem_pr). Shapes from UniXNU_marble's QcomQrtr.c and MarbleModemTftp.h/.inc,
 * which name linux-msm/tqftpserv and RFCs 1350, 2347, 2348, 2349 and 7440. The modem can write one name, 512 bytes, in RAM: its own
 * check that a file service is there. No path in a request reaches anything but the archive. Every request is untrusted. */
#ifndef PONG_MODEM_FILES_H
#define PONG_MODEM_FILES_H
#include "../PongSensors/PongFastRpc.h"
#include "ipa/coachz_ipa_qmi.h"

/* ---- the service locator (QMI service 0x40, GET_DOMAIN_LIST) ---- */
/* From adspr, adspua, cdspr and modemr.jsn of pong's firmware; every domain also offers tms/servreg. */
static const struct { const char *domain; uint32_t instance; const char *service; } pong_domains[] = {
    {"msm/adsp/root_pd", 74, 0}, {"msm/adsp/audio_pd", 74, "avs/audio"}, {"msm/cdsp/root_pd", 76, 0}, {"msm/modem/root_pd", 180, "gps/gps_service"}};
enum { PongDomains = sizeof pong_domains / sizeof pong_domains[0], PongLocatorList = 0x21 };

/* The answer's length, 0 for what gets none. */
static inline uint32_t pong_locator_answer(const uint8_t *request, uint32_t n, uint8_t *out, uint32_t room) {
    struct ci_msg m;
    struct ci_buf b = {out, room, 0, 0};
    uint16_t size = 0, skip_size = 0;
    uint32_t total = 0, bytes = 1;
    bool offers[PongDomains];
    if (!ci_parse(request, n, &m) || m.type != CI_QMI_REQUEST || m.id != PongLocatorList) return 0;
    const uint8_t *name = ci_find(&m, 1, &size), *skip = ci_find(&m, 0x10, &skip_size);
    if (!name || (skip && skip_size != 4)) return 0;
    while (size && !name[size - 1]) --size;  /* a sender may count the terminating zero */
    const uint32_t first = skip ? ci_le32(skip) : 0;
    for (unsigned i = 0; i < PongDomains; ++i) {
        const char *s = pong_domains[i].service;
        offers[i] = (size == 11 && !memcmp(name, "tms/servreg", 11)) || (s && strlen(s) == size && !memcmp(name, s, size));
        if (offers[i] && total++ < first) offers[i] = false;
        if (offers[i]) bytes += 1 + (uint32_t)strlen(pong_domains[i].domain) + 9;
    }
    ci_header(&b, CI_QMI_RESPONSE, m.txn, m.id);
    ci_u8(&b, 2); ci_u16(&b, 4); ci_u32(&b, 0);
    ci_u8(&b, 0x10); ci_u16(&b, 2); ci_u16(&b, (uint16_t)total);
    ci_u8(&b, 0x11); ci_u16(&b, 2); ci_u16(&b, 1);  /* the list's revision */
    if (bytes > 1) {
        uint8_t count = 0;
        for (unsigned i = 0; i < PongDomains; ++i) count += offers[i];
        ci_u8(&b, 0x12); ci_u16(&b, (uint16_t)bytes); ci_u8(&b, count);
        for (unsigned i = 0; i < PongDomains; ++i) if (offers[i]) {
            const uint32_t length = (uint32_t)strlen(pong_domains[i].domain);
            ci_u8(&b, (uint8_t)length); ci_put(&b, pong_domains[i].domain, length);
            ci_u32(&b, pong_domains[i].instance); ci_u8(&b, 0); ci_u32(&b, 0);  /* no service data */
        }
    }
    return (uint32_t)ci_finish(&b);
}

/* ---- the files (service 4096) ---- */
enum { PongTftpBlock = 7680, PongTftpWindow = 4, PongTftpSessions = 4, PongTftpExpireMs = 15000, PongTftpProbe = 512 };
enum { PongTftpNotFound = 1, PongTftpDenied = 2, PongTftpFull = 3, PongTftpIllegal = 4, PongTftpOption = 8 };
enum { PongOptBlock, PongOptTimeout, PongOptTotal, PongOptWindow, PongOptBytes, PongOptSeek, PongOpts };
static const char *const pong_tftp_option[PongOpts] = {"blksize", "timeoutms", "tsize", "wsize", "rsize", "seek"};
struct PongTftpRequest { char name[257]; uint32_t value[PongOpts], present; bool write, probe; };
struct PongTftp {
    const uint8_t *tar; size_t tar_bytes;
    /* One message from local session port `session` (0: the service's own port) to the peer; 0 when queued. */
    int (*send)(void *context, uint32_t session, uint32_t peer, const uint8_t *data, uint32_t n);
    void *context;
    struct { uint32_t peer, last, bytes, block, window, expires; const uint8_t *data; bool write, final; } at[PongTftpSessions];
    uint8_t *frame, probe[PongTftpProbe];  /* frame: PongTftpBlock + 4 bytes */
    uint32_t probe_bytes, requests, served, missing, refused, expired;
    bool probe_valid;
    struct { char name[56]; uint8_t write, error; } no[6];  /* what it did not get, each once, for the console */
    uint32_t nos;
};

static inline char pong_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static inline bool pong_same(const char *a, const char *b) {  /* the modem's firmware is a FAT volume */
    while (*a && pong_lower(*a) == pong_lower(*b)) ++a, ++b;
    return pong_lower(*a) == pong_lower(*b);
}
/* The next nonempty zero-terminated string, NULL when there is none. */
static inline const char *pong_tftp_field(const uint8_t *p, uint32_t n, uint32_t *at) {
    const uint32_t begin = *at;
    while (*at < n && p[*at]) ++*at;
    if (*at == n || *at == begin) return 0;
    ++*at;
    return (const char *)p + begin;
}
static inline bool pong_tftp_number(const char *s, uint32_t *value) {
    uint64_t v = 0;
    for (; *s; ++s) if (*s < '0' || *s > '9' || (v = v * 10 + (uint32_t)(*s - '0')) > UINT32_MAX) return false;
    *value = (uint32_t)v;
    return true;
}
/* 0, or the TFTP error to answer with. */
static inline uint32_t pong_tftp_parse(const uint8_t *p, uint32_t n, struct PongTftpRequest *r) {
    static const char prefix[] = "/readonly/firmware/image/";
    uint32_t at = 2;
    memset(r, 0, sizeof *r);
    r->value[PongOptBlock] = 512; r->value[PongOptWindow] = 1;
    if (n < 4 || n > 1024 || p[0] || (p[1] != 1 && p[1] != 2)) return PongTftpIllegal;
    r->write = p[1] == 2;
    const char *path = pong_tftp_field(p, n, &at), *kind = path ? pong_tftp_field(p, n, &at) : 0;
    if (!kind || !pong_same(kind, "octet")) return PongTftpIllegal;
    r->probe = !strcmp(path, "/readwrite/server_check.txt");
    if (!r->probe) {
        if (r->write) return PongTftpDenied;
        if (strncmp(path, prefix, sizeof prefix - 1)) return PongTftpNotFound;
        path += sizeof prefix - 1;
        if (!*path || strlen(path) >= sizeof r->name) return PongTftpNotFound;
        memcpy(r->name, path, strlen(path));
    }
    while (at < n) {
        const char *key = pong_tftp_field(p, n, &at), *text = key ? pong_tftp_field(p, n, &at) : 0;
        uint32_t v = 0, k = 0;
        if (!text) return PongTftpOption;
        while (k < PongOpts && !pong_same(key, pong_tftp_option[k])) ++k;
        if (k == PongOpts) continue;
        if (r->present & 1u << k || !pong_tftp_number(text, &v)) return PongTftpOption;
        r->present |= 1u << k;
        if (k == PongOptBlock) { if (v < 8) return PongTftpOption; if (v > PongTftpBlock) v = PongTftpBlock; }
        if (k == PongOptWindow) { if (!v) return PongTftpOption; if (v > PongTftpWindow) v = PongTftpWindow; if (r->write) v = 1; }
        if (r->write && ((k == PongOptTotal && v > PongTftpProbe) || (k == PongOptSeek && v))) return PongTftpFull;
        r->value[k] = v;
    }
    return 0;
}
/* The options granted, as an OACK. */
static inline uint32_t pong_tftp_oack(const struct PongTftpRequest *r, uint8_t *out, uint32_t room) {
    struct ci_buf b = {out, room, 0, 0};
    ci_u8(&b, 0); ci_u8(&b, 6);
    for (unsigned k = 0; k < PongOpts; ++k) if (r->present & 1u << k) {
        char digits[11];
        unsigned at = sizeof digits - 1;
        uint32_t v = r->value[k];
        digits[at] = 0;
        do digits[--at] = (char)('0' + v % 10); while (v /= 10);
        ci_put(&b, pong_tftp_option[k], strlen(pong_tftp_option[k]) + 1);
        ci_put(&b, digits + at, sizeof digits - at);
    }
    return b.overflow ? 0 : (uint32_t)b.len;
}
static inline const uint8_t *pong_tftp_file(const struct PongTftp *t, const char *wanted, uint64_t *size) {
    char name[257];
    size_t at = 0;
    const uint8_t *data;
    while (pong_tar_next(t->tar, t->tar_bytes, &at, name, &data, size)) if (pong_same(name, wanted)) return data;
    return 0;
}
static inline void pong_tftp_end(struct PongTftp *t, uint32_t i) { memset(&t->at[i], 0, sizeof t->at[i]); }
static inline void pong_tftp_error(struct PongTftp *t, uint32_t session, uint32_t peer, uint32_t error) {
    const uint8_t message[] = {0, 5, 0, (uint8_t)error, 'n', 'o', 0};
    if (error != PongTftpNotFound) t->refused++;
    t->send(t->context, session, peer, message, sizeof message);
}
/* The window after block `last`. QRTR loses nothing, so nothing is sent twice. */
static inline void pong_tftp_window(struct PongTftp *t, uint32_t i) {
    for (uint32_t k = 0; k < t->at[i].window && !t->at[i].final; ++k) {
        const uint32_t id = t->at[i].last + 1, from = t->at[i].last * t->at[i].block, left = t->at[i].bytes - from;
        const uint32_t n = left < t->at[i].block ? left : t->at[i].block;
        const uint8_t head[4] = {0, 3, (uint8_t)(id >> 8), (uint8_t)id};
        memcpy(t->frame, head, 4);
        if (n) memcpy(t->frame + 4, t->at[i].data + from, n);
        if (t->send(t->context, i + 1, t->at[i].peer, t->frame, n + 4)) { pong_tftp_end(t, i); return; }
        t->at[i].last = id;
        t->at[i].final = n < t->at[i].block;
    }
}
/* The path of a refused request, long numbers blotted out: no name of the owner's may reach the console. */
static inline void pong_tftp_note(struct PongTftp *t, const uint8_t *p, uint32_t n, uint32_t error) {
    char name[sizeof t->no[0].name] = {0};
    uint32_t digits = 0;
    for (uint32_t i = 0; i < sizeof name - 1 && i + 2 < n && p[i + 2]; ++i) {
        name[i] = p[i + 2] > ' ' && p[i + 2] < 127 ? (char)p[i + 2] : '?';
        digits = name[i] >= '0' && name[i] <= '9' ? digits + 1 : 0;
        if (digits > 5) name[i] = '#';
    }
    for (uint32_t k = 0; k < t->nos; ++k) if (!strcmp(t->no[k].name, name) && t->no[k].write == (n > 1 && p[1] == 2)) return;
    if (t->nos == sizeof t->no / sizeof t->no[0]) return;
    memcpy(t->no[t->nos].name, name, sizeof name);
    t->no[t->nos].write = n > 1 && p[1] == 2; t->no[t->nos++].error = (uint8_t)error;
}
static inline void pong_tftp_request(struct PongTftp *t, uint32_t peer, const uint8_t *p, uint32_t n, uint32_t now) {
    struct PongTftpRequest r;
    uint32_t i = PongTftpSessions, error = pong_tftp_parse(p, n, &r);
    uint64_t total = 0;
    const uint8_t *data = 0;
    t->requests++;
    if (error == PongTftpNotFound) t->missing++;
    if (error) { pong_tftp_note(t, p, n, error); pong_tftp_error(t, 0, peer, error); return; }
    for (uint32_t k = 0; k < PongTftpSessions; ++k) {
        if (t->at[k].peer == peer) { i = k; break; }
        if (i == PongTftpSessions && !t->at[k].peer) i = k;
    }
    if (i == PongTftpSessions) { pong_tftp_error(t, 0, peer, 0); return; }
    pong_tftp_end(t, i);
    if (r.probe) {
        for (uint32_t k = 0; k < PongTftpSessions; ++k)
            if (r.write && t->at[k].peer && t->at[k].data == t->probe) { pong_tftp_error(t, i + 1, peer, PongTftpDenied); return; }
        if (r.write) { t->probe_valid = false; t->probe_bytes = 0; }
        else if (!t->probe_valid) { pong_tftp_note(t, p, n, PongTftpNotFound); pong_tftp_error(t, i + 1, peer, PongTftpNotFound); return; }
        data = t->probe; total = t->probe_bytes;
    } else if (!(data = pong_tftp_file(t, r.name, &total))) {
        t->missing++;
        pong_tftp_note(t, p, n, PongTftpNotFound);
        pong_tftp_error(t, i + 1, peer, PongTftpNotFound);
        return;
    }
    if (!r.write) r.value[PongOptTotal] = (uint32_t)total;
    uint64_t bytes = r.value[PongOptSeek] > total ? 0 : total - r.value[PongOptSeek];
    if (r.present & 1u << PongOptBytes && r.value[PongOptBytes] < bytes) bytes = r.value[PongOptBytes];
    if (r.value[PongOptSeek] > total || bytes / r.value[PongOptBlock] >= 65535) { pong_tftp_note(t, p, n, PongTftpOption); pong_tftp_error(t, i + 1, peer, PongTftpOption); return; }
    t->at[i].peer = peer; t->at[i].data = r.write ? data : data + r.value[PongOptSeek]; t->at[i].bytes = (uint32_t)bytes;
    t->at[i].block = r.value[PongOptBlock]; t->at[i].window = r.value[PongOptWindow]; t->at[i].write = r.write;
    t->at[i].expires = now + PongTftpExpireMs;
    if (r.present) {
        n = pong_tftp_oack(&r, t->frame, PongTftpBlock + 4);
        if (t->send(t->context, i + 1, peer, t->frame, n)) pong_tftp_end(t, i);
    } else if (r.write) {
        const uint8_t ack[4] = {0, 4, 0, 0};
        if (t->send(t->context, i + 1, peer, ack, 4)) pong_tftp_end(t, i);
    } else pong_tftp_window(t, i);
}
/* A datagram for session port `session`. */
static inline void pong_tftp_input(struct PongTftp *t, uint32_t session, uint32_t peer, const uint8_t *p, uint32_t n, uint32_t now) {
    if (session > PongTftpSessions || !peer) return;
    if (!session) { pong_tftp_request(t, peer, p, n, now); return; }
    const uint32_t i = session - 1;
    if (t->at[i].peer != peer || n < 4 || p[0]) return;
    const uint32_t id = (uint32_t)p[2] << 8 | p[3];
    if (p[1] == 5) { pong_tftp_end(t, i); return; }
    t->at[i].expires = now + PongTftpExpireMs;
    if (t->at[i].write) {
        const uint8_t ack[4] = {0, 4, p[2], p[3]};
        n -= 4;
        if (p[1] != 3 || id != t->at[i].last + 1 || n > t->at[i].block || n > PongTftpProbe - t->probe_bytes) {
            pong_tftp_end(t, i); pong_tftp_error(t, session, peer, PongTftpFull); return;
        }
        memcpy(t->probe + t->probe_bytes, p + 4, n);
        t->probe_bytes += n; t->at[i].last = id;
        const bool failed = t->send(t->context, session, peer, ack, 4) != 0;
        if (n < t->at[i].block && !failed) t->probe_valid = true;
        if (n < t->at[i].block || failed) pong_tftp_end(t, i);
    } else if (p[1] == 4 && id == t->at[i].last) {
        if (t->at[i].final) { t->served++; pong_tftp_end(t, i); }
        else pong_tftp_window(t, i);
    }
}
static inline void pong_tftp_poll(struct PongTftp *t, uint32_t now) {
    for (uint32_t i = 0; i < PongTftpSessions; ++i)
        if (t->at[i].peer && (int32_t)(now - t->at[i].expires) >= 0) { t->expired++; pong_tftp_end(t, i); }
}
#endif
