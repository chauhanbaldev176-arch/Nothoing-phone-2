/* SPDX-License-Identifier: APSL-2.0 */
/* Client of Qualcomm's sensor hub: QRTR datagrams -> QMI service 400 -> protobuf. Message shapes adapted from edge30-port's
 * kernel/drivers/board/{ssc.c,qrtr_frame.h}. No XNU dependency, no floating point, no allocation. The caller serialises every call.
 * Everything received is another processor's data: no length in it is trusted. */
#ifndef PONG_SSC_H
#define PONG_SSC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "PongQrtr.h"

enum { PongAccel, PongGyro, PongMag, PongLight, PongProximity, PongSensorCount };
enum { PongCalMag, PongCalGyro, PongCalCount };
enum { PongSscMaxSend = 256 };
#define PONG_SNS_DELIVERY_WAKEUP    0u
#define PONG_SNS_DELIVERY_NO_WAKEUP 1u

struct PongSsc {
    int (*send)(void *context, const uint8_t *data, uint32_t length);                 /* one QRTR datagram; 0 when queued */
    void (*sample)(void *context, unsigned sensor, const uint32_t value[3]);          /* IEEE float bits; proximity: [0] = 1 near */
    void *context;
    uint32_t wanted;                    /* bit per sensor to stream */
    uint32_t dsp_node, node, port;      /* the hub's address; port 0: not there */
    uint32_t found, started;            /* bit per sensor */
    uint32_t reports, refused, malformed;
    uint16_t transaction;
    uint64_t next_lookup_ms;
    struct { uint64_t low, high; } id[PongSensorCount];
    /* Optional per-sensor overrides (0 = use pong_ssc_kind default). */
    uint32_t rate_bits[PongSensorCount];     /* IEEE-754 float32 Hz */
    uint32_t sample_us[PongSensorCount];     /* period in us, for batch_spec guard */
    uint32_t batch_us[PongSensorCount];      /* 0 = omit batch_spec */
    /* Optional NamiOS SEE hardware calibration streams (mag_cal, gyro_cal). */
    bool cal_enabled;
    uint32_t cal_found, cal_started;
    struct { uint64_t low, high; } cal_id[PongCalCount];
    uint32_t cal_bias_bits[PongCalCount][3]; /* raw IEEE-754 float32 bias */
    uint32_t cal_status[PongCalCount];       /* 0=uncal, 1..3=accuracy */
    bool cal_valid[PongCalCount];
    uint32_t cal_samples[PongCalCount];
};

#define PONG_QRTR_PORT 0x4000u
#define PONG_SSC_SERVICE 400u
#define PONG_SSC_LOOKUP UINT64_C(0xabababababababab)

static const struct { const char *type; bool on_change; uint32_t rate; bool no_wakeup; } pong_ssc_kind[PongSensorCount] = {
    {"accel", false, 0x42480000u, true},          /* 50 Hz, NO_WAKEUP */
    {"gyro", false, 0x42480000u, true},           /* 50 Hz, NO_WAKEUP */
    {"mag", false, 0x41c80000u, true},            /* 25 Hz, NO_WAKEUP */
    {"ambient_light", true, 0, true},             /* on-change, NO_WAKEUP */
    {"proximity", true, 0, false},                /* on-change, WAKEUP (pocket/call) */
};
static const char *const pong_ssc_cal_type[PongCalCount] = {"mag_cal", "gyro_cal"};

/* Pure integer uint32 -> IEEE-754 float32 bits (zero FP instructions). */
static inline uint32_t pong_u32_to_f32_bits(uint32_t v) {
    if (!v) return 0u;
    unsigned msb = 31u;
    while (msb > 0u && !((v >> msb) & 1u)) msb--;
    uint32_t mant = (msb > 23u) ? (v >> (msb - 23u)) : (v << (23u - msb));
    return ((msb + 127u) << 23) | (mant & 0x7fffffu);
}

/* ---- protobuf ---- */
struct PongPbOut { uint8_t *at; uint32_t room, length; bool overflow; };
static inline void pong_pb_byte(struct PongPbOut *p, uint8_t b) { if (p->length < p->room) p->at[p->length++] = b; else p->overflow = true; }
static inline void pong_pb_varint(struct PongPbOut *p, uint64_t v) { do { pong_pb_byte(p, (uint8_t)((v & 0x7f) | (v > 0x7f ? 0x80 : 0))); v >>= 7; } while (v); }
static inline void pong_pb_int(struct PongPbOut *p, unsigned field, uint64_t v) { pong_pb_varint(p, field << 3); pong_pb_varint(p, v); }
static inline void pong_pb_fixed(struct PongPbOut *p, unsigned field, uint64_t v, unsigned bytes) {
    pong_pb_varint(p, field << 3 | (bytes == 8 ? 1 : 5));
    for (unsigned i = 0; i < bytes; ++i) pong_pb_byte(p, (uint8_t)(v >> (8 * i)));
}
static inline void pong_pb_bytes(struct PongPbOut *p, unsigned field, const void *data, uint32_t n) {
    pong_pb_varint(p, field << 3 | 2); pong_pb_varint(p, n);
    for (uint32_t i = 0; i < n; ++i) pong_pb_byte(p, ((const uint8_t *)data)[i]);
}
struct PongPbIn { const uint8_t *at, *end; bool bad; };
struct PongPbField { unsigned number, wire; uint64_t value; const uint8_t *data; uint32_t length; };
static inline bool pong_pb_read_varint(struct PongPbIn *r, uint64_t *v) {
    *v = 0;
    for (unsigned shift = 0; shift < 64 && r->at < r->end; shift += 7) {
        const uint8_t b = *r->at++;
        *v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    r->bad = true;
    return false;
}
/* The next field; false at the end, or with bad set when the bytes are broken. */
static inline bool pong_pb_next(struct PongPbIn *r, struct PongPbField *f) {
    uint64_t key;
    memset(f, 0, sizeof *f);
    if (r->bad || r->at == r->end || !pong_pb_read_varint(r, &key)) return false;
    f->number = (unsigned)(key >> 3); f->wire = (unsigned)(key & 7);
    if (f->wire == 0) return pong_pb_read_varint(r, &f->value);
    if (f->wire == 1 || f->wire == 5) {
        const unsigned n = f->wire == 1 ? 8 : 4;
        if ((size_t)(r->end - r->at) < n) { r->bad = true; return false; }
        for (unsigned i = 0; i < n; ++i) f->value |= (uint64_t)r->at[i] << (8 * i);
        r->at += n;
        return true;
    }
    if (f->wire != 2 || !pong_pb_read_varint(r, &f->value) || f->value > (uint64_t)(r->end - r->at)) { r->bad = true; return false; }
    f->data = r->at; f->length = (uint32_t)f->value; r->at += f->length;
    return true;
}

/* ---- sending ---- */
static inline int pong_qrtr_send(struct PongSsc *s, uint32_t type, uint32_t from, uint32_t node, uint32_t port, const uint8_t *data, uint32_t n) {
    uint8_t out[32 + PongSscMaxSend];
    n = pong_qrtr_build(out, sizeof out, type, from, node, port, data, n);
    return n ? s->send(s->context, out, n) : -1;
}
static inline int pong_ssc_request_ex(struct PongSsc *s, uint64_t low, uint64_t high, uint32_t message,
                                      uint8_t delivery, uint32_t batch_us, const uint8_t *body, uint32_t length) {
    uint8_t id[24], batch[16], body_buffer[112], frame[PongSscMaxSend];
    const uint8_t who[4] = {0x08, 1, 0x10, (uint8_t)(delivery ? 1 : 0)};  /* field 1 client=AP, field 2 wakeup_config */
    struct PongPbOut i = {id, sizeof id, 0, false}, bt = {batch, sizeof batch, 0, false},
                     b = {body_buffer, sizeof body_buffer, 0, false}, r = {frame + 12, sizeof frame - 16, 0, false};
    pong_pb_fixed(&i, 1, low, 8); pong_pb_fixed(&i, 2, high, 8);
    if (batch_us) {
        /* NamiOS sensors.md:11: omit flush_period unless > batch_period to avoid redundant SNS_MSG_FLUSH_EVENT wakeups. */
        pong_pb_int(&bt, 1, batch_us);
        pong_pb_bytes(&b, 1, batch, bt.length);
    }
    if (length) pong_pb_bytes(&b, 2, body, length);
    pong_pb_bytes(&r, 1, id, i.length); pong_pb_fixed(&r, 2, message, 4);
    pong_pb_bytes(&r, 3, who, sizeof who); pong_pb_bytes(&r, 4, body_buffer, b.length);
    if (!s->port || i.overflow || bt.overflow || b.overflow || r.overflow) return -1;
    /* QMI: header, TLV 1 (counted request bytes), TLV 0x10 (report type 1: large). */
    const uint32_t n = 5 + r.length + 4;
    if (!++s->transaction) s->transaction = 1;
    const uint8_t head[12] = {0, (uint8_t)s->transaction, (uint8_t)(s->transaction >> 8), 0x20, 0, (uint8_t)n, (uint8_t)(n >> 8),
                              1, (uint8_t)(r.length + 2), (uint8_t)((r.length + 2) >> 8), (uint8_t)r.length, (uint8_t)(r.length >> 8)};
    const uint8_t tail[4] = {0x10, 1, 0, 1};
    memcpy(frame, head, sizeof head); memcpy(frame + 12 + r.length, tail, sizeof tail);
    return pong_qrtr_send(s, PongQrtrData, PONG_QRTR_PORT, s->node, s->port, frame, 7 + n);
}
static inline int pong_ssc_request(struct PongSsc *s, uint64_t low, uint64_t high, uint32_t message, const uint8_t *body, uint32_t length) {
    return pong_ssc_request_ex(s, low, high, message, PONG_SNS_DELIVERY_WAKEUP, 0u, body, length);
}
/* Dynamically update a streaming sensor's sample interval (from IOHIDEventService::setProperties("ReportInterval")). */
static inline void pong_ssc_set_rate(struct PongSsc *s, unsigned k, uint32_t interval_us) {
    if (!s || k >= PongSensorCount || pong_ssc_kind[k].on_change || !interval_us) return;
    uint32_t hz = 1000000u / interval_us;
    if (hz < 1u) hz = 1u;
    if (hz > 200u) hz = 200u;
    const uint32_t bits = pong_u32_to_f32_bits(hz);
    if (s->rate_bits[k] == bits && s->sample_us[k] == interval_us) return;
    s->rate_bits[k] = bits;
    s->sample_us[k] = interval_us;
    s->started &= ~(1u << k);  /* re-request on next tick */
}
/* Call regularly. The hub learns its sensors only after reading its registry (tens of seconds), so lookups repeat until all are found. */
static inline void pong_ssc_tick(struct PongSsc *s, uint64_t now_ms) {
    if (!s->port) return;
    const bool lookup = now_ms >= s->next_lookup_ms;
    if (lookup) s->next_lookup_ms = now_ms + 5000;
    for (unsigned k = 0; k < PongSensorCount; ++k) {
        const uint32_t bit = 1u << k;
        uint8_t body[48];
        struct PongPbOut p = {body, sizeof body, 0, false};
        if (!(s->wanted & bit) || (s->started & bit)) continue;
        if (!(s->found & bit)) {
            if (!lookup) continue;
            pong_pb_bytes(&p, 1, pong_ssc_kind[k].type, (uint32_t)strlen(pong_ssc_kind[k].type));
            pong_pb_int(&p, 2, 1); pong_pb_int(&p, 3, 1);  /* tell us of changes; only the default sensor */
            (void)pong_ssc_request(s, PONG_SSC_LOOKUP, PONG_SSC_LOOKUP, 512, body, p.length);
            continue;
        }
        uint32_t batch = 0u;
        if (!pong_ssc_kind[k].on_change) {
            const uint32_t rate = s->rate_bits[k] ? s->rate_bits[k] : pong_ssc_kind[k].rate;
            pong_pb_fixed(&p, 1, rate, 4);
            /* Only attach batch_spec when strictly larger than sample_period (NamiOS sensors.md:11). */
            if (s->batch_us[k] && s->sample_us[k] && s->batch_us[k] > s->sample_us[k]) batch = s->batch_us[k];
        }
        const uint8_t deliv = pong_ssc_kind[k].no_wakeup ? PONG_SNS_DELIVERY_NO_WAKEUP : PONG_SNS_DELIVERY_WAKEUP;
        if (!pong_ssc_request_ex(s, s->id[k].low, s->id[k].high, pong_ssc_kind[k].on_change ? 514 : 513, deliv, batch, body, p.length))
            s->started |= bit;
    }
    if (s->cal_enabled) {
        for (unsigned c = 0; c < PongCalCount; ++c) {
            const uint32_t bit = 1u << c;
            if (s->cal_started & bit) continue;
            if (!(s->cal_found & bit)) {
                if (!lookup) continue;
                uint8_t body[48];
                struct PongPbOut p = {body, sizeof body, 0, false};
                pong_pb_bytes(&p, 1, pong_ssc_cal_type[c], (uint32_t)strlen(pong_ssc_cal_type[c]));
                pong_pb_int(&p, 2, 1); pong_pb_int(&p, 3, 1);
                (void)pong_ssc_request(s, PONG_SSC_LOOKUP, PONG_SSC_LOOKUP, 512, body, p.length);
                continue;
            }
            if (!pong_ssc_request_ex(s, s->cal_id[c].low, s->cal_id[c].high, 514, PONG_SNS_DELIVERY_NO_WAKEUP, 0u, NULL, 0u))
                s->cal_started |= bit;
        }
    }
}
/* The link went away: forget the hub (its ids and streams die with it). */
static inline void pong_ssc_down(struct PongSsc *s) {
    s->dsp_node = s->node = s->port = s->found = s->started = 0;
    s->cal_found = s->cal_started = 0;
    s->next_lookup_ms = 0;
}

/* ---- receiving ---- */
static inline bool pong_ssc_id(const struct PongPbField *f, uint64_t *low, uint64_t *high) {
    struct PongPbIn r = {f->data, f->data + f->length, false};
    struct PongPbField x;
    unsigned seen = 0;
    while (pong_pb_next(&r, &x)) {
        if (x.wire == 1 && x.number == 1) { *low = x.value; seen |= 1; }
        if (x.wire == 1 && x.number == 2) { *high = x.value; seen |= 2; }
    }
    return !r.bad && seen == 3;
}
static inline void pong_ssc_lookup_event(struct PongSsc *s, const uint8_t *data, uint32_t length) {
    struct PongPbIn r = {data, data + length, false};
    struct PongPbField f, type = {};
    uint64_t low = 0, high = 0;
    bool have = false;
    while (pong_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == 2) type = f;
        else if (f.number == 2 && f.wire == 2 && !have) have = pong_ssc_id(&f, &low, &high);
    }
    if (r.bad) { s->malformed++; return; }
    if (!have) return;
    for (unsigned k = 0; k < PongSensorCount; ++k)
        if (type.length == strlen(pong_ssc_kind[k].type) && !memcmp(type.data, pong_ssc_kind[k].type, type.length) && !(s->found & 1u << k)) {
            s->id[k].low = low; s->id[k].high = high; s->found |= 1u << k;
        }
    if (s->cal_enabled) {
        for (unsigned c = 0; c < PongCalCount; ++c)
            if (type.length == strlen(pong_ssc_cal_type[c]) && !memcmp(type.data, pong_ssc_cal_type[c], type.length) && !(s->cal_found & 1u << c)) {
                s->cal_id[c].low = low; s->cal_id[c].high = high; s->cal_found |= 1u << c;
            }
    }
}
static inline void pong_ssc_cal_event(struct PongSsc *s, unsigned c, uint32_t message, const uint8_t *data, uint32_t length) {
    if (message != 1025 && message != 1026) return;
    struct PongPbIn r = {data, data + length, false};
    struct PongPbField f;
    uint32_t v[3] = {0}, n = 0, status = 0;
    while (pong_pb_next(&r, &f)) {
        if (f.number == 1) {
            if (f.wire == 5 && n < 3) v[n++] = (uint32_t)f.value;
            else if (f.wire == 2) for (uint32_t i = 0; i + 4 <= f.length && n < 3; i += 4) v[n++] = pong_le32(f.data + i);
        } else if (f.number == 2 && f.wire == 0) {
            status = (uint32_t)f.value;
        }
    }
    if (r.bad || n < 3) return;
    for (unsigned i = 0; i < 3; ++i) if (!((v[i] >> 23 & 0xff) != 0xff)) return;
    for (unsigned i = 0; i < 3; ++i) s->cal_bias_bits[c][i] = v[i];
    s->cal_status[c] = status;
    s->cal_valid[c] = true;
    s->cal_samples[c]++;
}
static inline bool pong_float_finite(uint32_t bits) { return (bits >> 23 & 0xff) != 0xff; }
static inline void pong_ssc_sample_event(struct PongSsc *s, unsigned k, uint32_t message, const uint8_t *data, uint32_t length) {
    struct PongPbIn r = {data, data + length, false};
    struct PongPbField f;
    uint32_t v[3] = {0}, n = 0;
    const uint32_t need = k <= PongMag ? 3 : 1;
    if ((message == 769 || message == 1031) && k == PongProximity) { /* {1 near, 2 raw reading} */
        while (pong_pb_next(&r, &f)) if (f.number == 1 && f.wire == 0) { v[0] = f.value == 1; n = 1; }
    } else if (message == 1025 || message == 1026) {                   /* {1 floats, single or packed; 2 accuracy} */
        while (pong_pb_next(&r, &f)) {
            if (f.number != 1) continue;
            if (f.wire == 5 && n < 3) v[n++] = (uint32_t)f.value;
            else if (f.wire == 2) for (uint32_t i = 0; i + 4 <= f.length && n < 3; i += 4) v[n++] = pong_le32(f.data + i);
        }
        for (unsigned i = 0; i < need; ++i) if (!pong_float_finite(v[i])) r.bad = true;
        if (k == PongProximity) v[0] = v[0] >= 0x3f000000u && !(v[0] >> 31);  /* some hubs send 1.0 near, 0.0 far */
    } else return;                                  /* a stream's configuration, attributes: not needed */
    if (r.bad || n < need) { s->malformed++; return; }
    s->sample(s->context, k, v);
}
static inline void pong_ssc_report(struct PongSsc *s, const uint8_t *data, uint32_t length) {
    struct PongPbIn r = {data, data + length, false};
    struct PongPbField f;
    uint64_t low = 0, high = 0;
    bool have = false;
    s->reports++;
    while (pong_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == 2) { have = pong_ssc_id(&f, &low, &high); continue; }
        if (f.number != 2 || f.wire != 2 || !have) continue;
        struct PongPbIn e = {f.data, f.data + f.length, false};
        struct PongPbField x, body = {};
        uint32_t message = 0;
        while (pong_pb_next(&e, &x)) {
            if (x.number == 1 && x.wire == 5) message = (uint32_t)x.value;
            else if (x.number == 3 && x.wire == 2) body = x;
        }
        if (e.bad) { s->malformed++; continue; }
        if (!body.data) continue;
        if (low == PONG_SSC_LOOKUP && high == PONG_SSC_LOOKUP) { if (message == 768) pong_ssc_lookup_event(s, body.data, body.length); continue; }
        for (unsigned k = 0; k < PongSensorCount; ++k)
            if ((s->found & 1u << k) && s->id[k].low == low && s->id[k].high == high) pong_ssc_sample_event(s, k, message, body.data, body.length);
        if (s->cal_enabled) {
            for (unsigned c = 0; c < PongCalCount; ++c)
                if ((s->cal_found & 1u << c) && s->cal_id[c].low == low && s->cal_id[c].high == high) pong_ssc_cal_event(s, c, message, body.data, body.length);
        }
    }
    if (r.bad) s->malformed++;
}
static inline void pong_ssc_qmi(struct PongSsc *s, const uint8_t *frame, uint32_t length) {
    if (length < 7) { s->malformed++; return; }
    const uint32_t message = frame[3] | (uint32_t)frame[4] << 8, size = frame[5] | (uint32_t)frame[6] << 8;
    if (size > length - 7) { s->malformed++; return; }
    const uint8_t *at = frame + 7, *end = at + size;
    while (end - at >= 3) {
        const uint8_t type = at[0];
        const uint32_t n = at[1] | (uint32_t)at[2] << 8;
        at += 3;
        if (n > (size_t)(end - at)) { s->malformed++; return; }
        if (frame[0] == 2 && type == 2 && n >= 4 && (at[0] | at[1])) s->refused++;
        if (frame[0] == 4 && type == 2 && n >= 2 && (message == 0x21 || message == 0x22)) {
            const uint32_t bytes = at[0] | (uint32_t)at[1] << 8;
            if (bytes > n - 2) { s->malformed++; return; }
            pong_ssc_report(s, at + 2, bytes);
        }
        at += n;
    }
}
/* One GLINK message of the IPCRTR channel. */
static inline void pong_ssc_input(struct PongSsc *s, const uint8_t *data, uint32_t length) {
    struct PongQrtrPacket p;
    if (!pong_qrtr_parse(data, length, &p)) { s->malformed++; return; }
    const uint32_t type = p.type, node = p.node, port = p.port, to = p.to, size = p.size;
    data = p.data;
    if (type == PongQrtrData) {
        if (p.confirm) {  /* flow control: without this answer the sender stops after a few datagrams */
            uint8_t resume[20] = {0};
            pong_put32(resume, PongQrtrResumeTx); pong_put32(resume + 4, PONG_QRTR_NODE); pong_put32(resume + 8, to);
            (void)pong_qrtr_send(s, PongQrtrResumeTx, to, node, port, resume, sizeof resume);
        }
        if (s->port && to == PONG_QRTR_PORT && node == s->node && port == s->port) pong_ssc_qmi(s, data, size);
        return;
    }
    if (type == PongQrtrHello) {
        if (s->dsp_node == node) return;
        uint8_t hello[20] = {PongQrtrHello};
        if (!pong_qrtr_send(s, PongQrtrHello, PONG_QRTR_CONTROL, node, PONG_QRTR_CONTROL, hello, sizeof hello)) s->dsp_node = node;
    } else if (type == PongQrtrBye) {
        pong_ssc_down(s);
    } else if ((type == PongQrtrNewServer || type == PongQrtrDelServer) && size >= 20 && pong_le32(data + 4) == PONG_SSC_SERVICE) {
        const uint32_t at_node = pong_le32(data + 12), at_port = pong_le32(data + 16);
        if (type == PongQrtrNewServer && !s->port) { s->node = at_node; s->port = at_port; s->next_lookup_ms = 0; }
        else if (type == PongQrtrDelServer && s->node == at_node && s->port == at_port) { const uint32_t dsp = s->dsp_node; pong_ssc_down(s); s->dsp_node = dsp; }
    }
}
#endif
