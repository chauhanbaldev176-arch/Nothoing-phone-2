/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test: a fake sensor hub behind QRTR, then the HID report as iOS's IOHIDFamily scales it. */
#include "../PongSensorHid.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static struct PongSsc s;
static uint8_t sent[32][512]; static uint32_t sent_n[32], sents; static int refuse;
static unsigned got[PongSensorCount]; static uint32_t last[3];
static int fake_send(void *c, const uint8_t *d, uint32_t n) { (void)c; if (refuse) return -1; assert(n <= 512 && !(n & 3)); memcpy(sent[sents % 32], d, n); sent_n[sents++ % 32] = n; return 0; }
static void fake_sample(void *c, unsigned k, const uint32_t v[3]) { (void)c; got[k]++; memcpy(last, v, 12); }
static uint32_t bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

/* From an exact-size heap copy, so ASan sees any read past the end. */
static void input(const uint8_t *d, uint32_t n) { uint8_t *p = malloc(n ? n : 1); memcpy(p, d, n); pong_ssc_input(&s, p, n); free(p); }
static uint32_t frame(uint8_t *o, int v3, uint32_t type, uint32_t port, uint32_t to, int confirm, const uint8_t *d, uint32_t n) {
    memset(o, 0, 32);
    if (v3) {
        o[0] = 3; o[1] = type; o[2] = confirm; pong_put32(o + 4, n); o[8] = 9; o[10] = port; o[11] = port >> 8; o[14] = to; o[15] = to >> 8;
        memcpy(o + 16, d, n); return 16 + n;
    }
    const uint32_t h[8] = {1, type, 9, port, confirm, n, 1, to};
    for (int i = 0; i < 8; ++i) pong_put32(o + 4 * i, h[i]);
    memcpy(o + 32, d, n); return 32 + n;
}
static uint32_t event(uint8_t *o, uint64_t low, uint64_t high, uint32_t msg, const uint8_t *body, uint32_t n) {
    uint8_t id[32], ev[256], rep[400]; struct PongPbOut i = {id, 32, 0, 0}, e = {ev, 256, 0, 0}, r = {rep, 400, 0, 0};
    pong_pb_fixed(&i, 1, low, 8); pong_pb_fixed(&i, 2, high, 8);
    pong_pb_fixed(&e, 1, msg, 4); pong_pb_fixed(&e, 2, 12345, 8); pong_pb_bytes(&e, 3, body, n);
    pong_pb_bytes(&r, 1, id, i.length); pong_pb_bytes(&r, 2, ev, e.length);
    const uint32_t total = 11 + 5 + r.length;
    const uint8_t h[] = {4, 1, 0, 0x22, 0, total, total >> 8, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, r.length + 2, (r.length + 2) >> 8, r.length, r.length >> 8};
    memcpy(o, h, sizeof h); memcpy(o + sizeof h, rep, r.length);
    assert(sizeof h + r.length == 7 + total); return 7 + total;
}
static void hub(uint64_t low, uint64_t high, uint32_t msg, const uint8_t *body, uint32_t n, int v3, int confirm) {
    uint8_t q[600], f[700]; const uint32_t m = event(q, low, high, msg, body, n); input(f, frame(f, v3, 1, 77, PONG_QRTR_PORT, confirm, q, m));
}
static void answer_lookup(unsigned k) {
    uint8_t id[32], b[96]; struct PongPbOut i = {id, 32, 0, 0}, p = {b, 96, 0, 0};
    pong_pb_fixed(&i, 1, 100 + k, 8); pong_pb_fixed(&i, 2, 200 + k, 8);
    pong_pb_bytes(&p, 1, pong_ssc_kind[k].type, strlen(pong_ssc_kind[k].type)); pong_pb_bytes(&p, 2, id, i.length);
    hub(PONG_SSC_LOOKUP, PONG_SSC_LOOKUP, 768, b, p.length, 1, 0);
}
static uint32_t floats(uint8_t *b, const float *v, int n, int packed) {
    struct PongPbOut p = {b, 64, 0, 0};
    if (packed) { uint8_t raw[12]; for (int i = 0; i < n; ++i) pong_put32(raw + 4 * i, bits(v[i])); pong_pb_bytes(&p, 1, raw, 4 * n); }
    else for (int i = 0; i < n; ++i) pong_pb_fixed(&p, 1, bits(v[i]), 4);
    pong_pb_int(&p, 2, 3); return p.length;
}
/* IOHIDElementPrivate::getScaledFixedValue(kIOHIDValueScaleTypeExponent) with exponent 0, on the descriptor's own numbers. */
struct Desc { int32_t lmin, lmax, pmin, pmax; uint32_t bits, page, usage, depth, driver; };
static struct Desc walk(const uint8_t *d, uint32_t n) {
    struct Desc r = {0}; uint32_t size = 0, count = 0, page = 0, last = 0;
    for (uint32_t i = 0; i < n;) {
        const uint8_t key = d[i++]; const uint32_t len = (key & 3) == 3 ? 4 : key & 3; int32_t v = 0; assert(i + len <= n);
        for (uint32_t j = 0; j < len; ++j) v |= (uint32_t)d[i + j] << (8 * j);
        const uint32_t u = v; if (len == 1) v = (int8_t)v; else if (len == 2) v = (int16_t)v; i += len;
        switch (key & 0xfc) {
        case 0x04: page = u; break; case 0x08: last = u; if (!r.usage) { r.page = page; r.usage = u; } break;
        case 0x14: r.lmin = v; break; case 0x24: r.lmax = v; break; case 0x34: r.pmin = v; break; case 0x44: r.pmax = v; break;
        case 0x18: case 0x28: break;
        case 0x74: size = u; break; case 0x94: count = u; break; case 0x80: r.bits += size * count; break;
        case 0xa0: r.depth++;  /* a pair the 27.2.1 event driver matches */
            if (page == 0x20 && (last == 0x12 || last == 0x73 || last == 0x7a || last == 0x8a || last == 0x8b)) r.driver = 1;
            break; case 0xc0: assert(r.depth); r.depth--; break; case 0x54: assert(!u); break; default: assert(0); }
    }
    assert(!r.depth); return r;
}
static double as_ios(unsigned k, const float *v, int axis) {
    uint32_t n, b[3] = {bits(v[0]), bits(v[1]), bits(v[2])}; uint8_t out[12]; const uint8_t *d = pong_hid_descriptor(k, &n);
    const struct Desc e = walk(d, n); assert(pong_hid_report(k, b, out) * 8 == e.bits);
    const int64_t in = (int64_t)(int32_t)pong_le32(out + 4 * axis) - e.lmin, factor = (int64_t)(e.pmax - e.pmin) << 16;
    assert(in >= 0 && in <= (int64_t)e.lmax - e.lmin);
    return (int32_t)(in * factor / ((int64_t)e.lmax - e.lmin) + ((int64_t)e.pmin * 65536)) / 65536.0;
}

int main(void) {
    s = (struct PongSsc){.send = fake_send, .sample = fake_sample, .wanted = 31};
    uint8_t f[700], c[20] = {PongQrtrHello}; pong_ssc_tick(&s, 0); assert(!sents);
    input(f, frame(f, 0, PongQrtrHello, PONG_QRTR_CONTROL, PONG_QRTR_CONTROL, 0, c, 20));
    assert(sents == 1 && sent_n[0] == 52 && pong_le32(sent[0] + 4) == 2 && pong_le32(sent[0] + 24) == 9 && s.dsp_node == 9);
    input(f, frame(f, 0, PongQrtrHello, PONG_QRTR_CONTROL, PONG_QRTR_CONTROL, 0, c, 20)); assert(sents == 1);
    memset(c, 0, 20); c[0] = 4; pong_put32(c + 4, 66); pong_put32(c + 12, 9); pong_put32(c + 16, 5);
    input(f, frame(f, 0, PongQrtrNewServer, PONG_QRTR_CONTROL, PONG_QRTR_CONTROL, 0, c, 20)); assert(!s.port);
    pong_put32(c + 4, 400); pong_put32(c + 16, 77);
    input(f, frame(f, 1, PongQrtrNewServer, 0xfffe, 0xfffe, 0, c, 20)); assert(s.port == 77 && s.node == 9);

    pong_ssc_tick(&s, 10); assert(sents == 6); pong_ssc_tick(&s, 5009); assert(sents == 6); pong_ssc_tick(&s, 5010); assert(sents == 11);
    { /* the accelerometer lookup, byte for byte */
        static const uint8_t want[] = {0, 6, 0, 0x20, 0, 58, 0, 1, 51, 0, 49, 0, 0x0a, 18, 9, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0x11, 0xab,
            0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0x15, 0, 2, 0, 0, 0x1a, 4, 8, 1, 0x10, 0, 0x22, 13, 0x12, 11, 0x0a, 5, 'a', 'c', 'c', 'e', 'l', 0x10, 1, 0x18, 1, 0x10, 1, 0, 1};
        (void)want; const uint8_t *q = sent[6] + 32; const uint32_t qn = pong_le32(sent[6] + 20);
        assert(qn == sizeof want + 0 && q[0] == 0 && q[3] == 0x20);
        assert(!memcmp(q + 12, want + 12, sizeof want - 12)); assert(q[5] + 7u == qn && q[8] == q[10] + 2);
    }
    for (unsigned k = 0; k < PongSensorCount; ++k) answer_lookup(k);
    assert(s.found == 31 && !s.malformed); refuse = 1; pong_ssc_tick(&s, 5020); assert(!s.started);  /* a full queue is tried again */
    refuse = 0; pong_ssc_tick(&s, 5021); assert(s.started == 31 && sents == 16); pong_ssc_tick(&s, 99999); assert(sents == 16);

    uint8_t b[64]; const float flat[3] = {0.5f, -1.25f, 9.80665f};
    for (int packed = 0; packed < 2; ++packed) { hub(100, 200, 1025, b, floats(b, flat, 3, packed), packed, 0); assert(got[0] == packed + 1u && last[2] == bits(9.80665f)); }
    hub(103, 203, 1025, b, floats(b, flat, 1, 0), 1, 0); assert(got[PongLight] == 1);
    { struct PongPbOut p = {b, 64, 0, 0}; pong_pb_int(&p, 1, 1); pong_pb_int(&p, 2, 900); hub(104, 204, 769, b, p.length, 1, 0); assert(got[PongProximity] == 1 && last[0] == 1); }
    { const float far[2] = {0, 30}; hub(104, 204, 1025, b, floats(b, far, 2, 1), 1, 0); assert(got[PongProximity] == 2 && last[0] == 0); }
    hub(100, 201, 1025, b, floats(b, flat, 3, 0), 1, 0); assert(got[0] == 2);                       /* another sensor's id */
    { const uint32_t before = sents; hub(100, 200, 1025, b, floats(b, flat, 3, 0), 0, 1); assert(sents == before + 1);  /* confirm -> resume */
      const uint8_t *q = sent[before % 32]; assert(pong_le32(q + 4) == 7 && pong_le32(q + 28) == 77 && pong_le32(q + 32) == 7 && pong_le32(q + 40) == PONG_QRTR_PORT); }
    assert(!s.malformed);
    { const float nan3[3] = {NAN, 0, 0}; const unsigned g = got[0]; hub(100, 200, 1025, b, floats(b, nan3, 3, 0), 1, 0); hub(100, 200, 1025, b, floats(b, flat, 2, 0), 1, 0); assert(got[0] == g && s.malformed == 2); }

    /* Apple's units through iOS's own scaling. */
    assert(fabs(as_ios(PongAccel, flat, 2) + 1.0) < 2e-5 && fabs(as_ios(PongAccel, flat, 0) + 0.5 / 9.80665) < 2e-5);
    { const float g[3] = {-3.14159f, 0.0012f, 1e9f}; assert(fabs(as_ios(PongGyro, g, 0) + 3.14159) < 3e-5 && fabs(as_ios(PongGyro, g, 1) - 0.0012) < 3e-5 && as_ios(PongGyro, g, 2) == 64); }
    { const float m[3] = {-48.6f, 1e-42f, -1e30f}; assert(fabs(as_ios(PongMag, m, 0) + 48.6) < 1e-3 && as_ios(PongMag, m, 1) == 0 && as_ios(PongMag, m, 2) == -8192); }
    { uint32_t n; const uint8_t *d; static const uint32_t usage[] = {3, 9, 10, 0, 8};
      for (unsigned k = 0; k < PongSensorCount; ++k) if ((d = pong_hid_descriptor(k, &n))) { const struct Desc e = walk(d, n); assert(e.page == 0xff00 && e.usage == usage[k] && e.driver); } else assert(k == PongLight); }

    { /* The orientation: gravity to UIDeviceOrientation, held near a diagonal and while moved, and its report. */
        static const float g = 9.80665f;  /* the hub's axes: up is positive */
        static const struct { float v[3]; unsigned held, want; } o[] = {{{0, 1, 0}, 0, 1}, {{0, -1, 0}, 1, 2}, {{1, 0, 0}, 1, 3}, {{-1, 0, 0}, 1, 4},
            {{0, 0, 1}, 1, 5}, {{0, 0, -1}, 1, 6}, {{.7f, .7f, 0}, 3, 3}, {{0, .55f, .83f}, 5, 5}, {{0, .55f, .83f}, 1, 1}, {{2, 0, 0}, 1, 1}, {{0, 0, 0}, 0, 0}};
        for (unsigned i = 0; i < sizeof o / sizeof *o; ++i) {
            uint32_t raw[3]; uint8_t r[12]; for (int a = 0; a < 3; ++a) raw[a] = bits(o[i].v[a] * g);
            pong_hid_report(PongAccel, raw, r); assert(pong_orientation(r, o[i].held) == o[i].want);
        }
        uint32_t n; const struct Desc e = walk(pong_hid_descriptor(PongOrientation, &n), sizeof pong_hid_orientation);
        uint8_t r[PongOrientationBytes]; assert(e.driver && e.page == 0x20 && e.usage == 0x8a && e.bits == 8 * sizeof r && n == sizeof pong_hid_orientation);
        pong_orientation_report(6, 1, 0x0102030405060708, r); assert(r[0] == 0 && r[1] == 8 && r[2] == 8 && r[9] == 1);
        pong_orientation_report(1, 0, 1, r); assert(r[0] == 1 && r[1] == 0);
    }

    /* Hostile bytes: every truncation, then random corruption of a good report. */
    uint8_t q[600]; const uint32_t qn = event(q, 100, 200, 1025, b, floats(b, flat, 3, 0)), fn = frame(f, 1, 1, 77, PONG_QRTR_PORT, 0, q, qn);
    for (uint32_t n = 0; n < fn; ++n) input(f, n);
    srand(1);
    for (int i = 0; i < 200000; ++i) { uint8_t g[700]; memcpy(g, f, fn); for (int j = rand() % 4 + 1; j--;) g[rand() % fn] = rand(); input(g, fn); if (!s.port) { s.port = 77; s.node = 9; } }

    c[0] = 5; s.port = 77; s.node = 9; input(f, frame(f, 1, PongQrtrDelServer, 0xfffe, 0xfffe, 0, c, 20)); assert(!s.port && !s.found && !s.started);
    puts("PongSsc host tests: PASS");
}
