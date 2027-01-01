/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The GPS client against a made-up receiver. The position in here is invented. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "../drivers/PongModem/PongGnss.h"
static uint16_t asked[64]; static uint32_t count; static uint8_t last[1088]; static uint32_t lastBytes;
static int sent(void *c, uint32_t service, struct PongCellPeer to, const uint8_t *d, uint32_t n) {
    struct ci_msg m;
    (void)c;
    assert(service == 16 && to.port && n <= sizeof last && pong_qmi_whole(d, n, &m) && m.type == CI_QMI_REQUEST);
    asked[count++ % 64] = m.id; memcpy(last, d, n); lastBytes = n;
    return 0;
}
static uint32_t report(uint8_t *out, uint32_t status, uint32_t technology, uint32_t hacc) {
    struct ci_buf b = {out, 256, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, 0x24);
    ci_tlv_u32(&b, 1, status);
    pong_gnss_u64(&b, 0x10, 0x4024000000000000ull);  /* 10.0 */
    pong_gnss_u64(&b, 0x11, 0x4034000000000000ull);  /* 20.0 */
    ci_tlv_u32(&b, 0x12, hacc);
    ci_tlv_u32(&b, 0x18, 0x3f800000);
    ci_tlv_u32(&b, 0x23, technology);
    pong_gnss_u64(&b, 0x25, 1700000000000ull);
    ci_u8(&b, 0x2c); ci_u16(&b, 5); ci_u8(&b, 2); ci_u16(&b, 5); ci_u16(&b, 9);
    return (uint32_t)ci_finish(&b);
}
static void ind_status(struct PongGnss *g, struct PongCellPeer a, uint16_t id, uint32_t status) {
    uint8_t m[32]; struct ci_buf b = {m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, id); ci_tlv_u32(&b, 1, status);
    pong_gnss_input(g, a, m, (uint32_t)ci_finish(&b));
}
static void ind_xtra_part(struct PongGnss *g, struct PongCellPeer a, uint32_t status, uint16_t part) {
    uint8_t m[32]; struct ci_buf b = {m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, 0xa7); ci_tlv_u32(&b, 1, status); pong_gnss_u16(&b, 0x10, part);
    pong_gnss_input(g, a, m, (uint32_t)ci_finish(&b));
}
int main(void) {
    struct PongGnss g = {.send = sent};
    const struct PongCellPeer none = {0, 0}, a = {0, 40}, moved = {0, 41};
    uint8_t m[256]; uint32_t n;
    assert(!pong_gnss_stale(1000, 1001) && !pong_gnss_stale(16000, 1000) && pong_gnss_stale(16001, 1000));   /* asked just after `now` was read */
    assert(!pong_gnss_stale(5, UINT32_MAX - 5) && pong_gnss_stale(15000, UINT32_MAX - 5));
    pong_gnss_poll(&g, none, true, 0); assert(!count);                     /* no service: nothing is sent */
    for (int i = 0; i < 8; ++i) pong_gnss_poll(&g, a, false, 0);        /* the service comes: on at once, then queries XTRA 0x37 & 0x36 */
    assert(count == 7 && asked[0] == 0x20 && asked[1] == 0x21 && asked[2] == 0x3a && asked[3] == 0x4a && asked[4] == 0x22 &&
           asked[5] == 0x37 && asked[6] == 0x36 && g.running);
    /* Verify indication statuses for 0x4a, 0x38, 0x39, 0x3a */
    assert(g.mode_status == -1 && g.time_status == -1 && g.pos_status == -1 && g.lock_status == -1);
    ind_status(&g, a, 0x4a, 0); ind_status(&g, a, 0x38, 0); ind_status(&g, a, 0x39, 2); ind_status(&g, a, 0x3a, 0);
    assert(g.mode_status == 0 && g.time_status == 0 && g.pos_status == 2 && g.lock_status == 0);
    /* Verify XTRA 0x37 validity, 0x36 source, 0x29 wanted, truncated URL list refusal */
    struct ci_buf b = {m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, 0x37); ci_tlv_u32(&b, 1, 0);
    ci_u8(&b, 0x10); ci_u16(&b, 10); ci_u32(&b, 1700000000u); ci_u32(&b, 0); ci_u16(&b, 48);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(g.xtra.validity_status == 0 && g.xtra.valid_from == 1700000000ull && g.xtra.valid_hours == 48);
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, 0x36);
    ci_u8(&b, 0x10); ci_u16(&b, 8); ci_u32(&b, 131072); ci_u32(&b, 1000);
    ci_u8(&b, 0x11); ci_u16(&b, 1 + 1 + 10); ci_u8(&b, 1); ci_u8(&b, 10); ci_put(&b, "https://a/", 10);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(g.xtra.max_file == 131072 && g.xtra.max_part == 1000 && g.xtra.servers == 1 && !strcmp(g.xtra.server[0], "https://a/"));
    /* Truncated server list must leave existing server intact */
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_INDICATION, 0, 0x29);
    ci_u8(&b, 0x01); ci_u16(&b, 8); ci_u32(&b, 65536); ci_u32(&b, 1000);
    ci_u8(&b, 0x10); ci_u16(&b, 4); ci_u8(&b, 1); ci_u8(&b, 10); ci_u8(&b, 'x'); ci_u8(&b, 'y');
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(g.xtra.requests == 1 && g.xtra.servers == 1 && !strcmp(g.xtra.server[0], "https://a/"));
    /* 3-part XTRA upload (2500 B at max_part=1000): 1000, 1000, 500 */
    uint8_t xbuf[2500]; for (unsigned i = 0; i < sizeof xbuf; ++i) xbuf[i] = (uint8_t)i;
    count = 0;
    assert(!pong_gnss_xtra_start(&g, xbuf, 0, 100));
    assert(pong_gnss_xtra_start(&g, xbuf, sizeof xbuf, 100));
    assert(!pong_gnss_xtra_poll(&g, 100) && count == 1 && asked[0] == 0xa7);
    /* Unrelated 0x24 report must not advance upload */
    n = report(m, 0, 2, 0x41200000); pong_gnss_input(&g, a, m, n);
    assert(!pong_gnss_xtra_poll(&g, 200) && count == 1);
    /* Stale part 99 must not advance part 1 */
    ind_xtra_part(&g, a, 0, 99);
    assert(!pong_gnss_xtra_poll(&g, 300) && count == 1);
    ind_xtra_part(&g, a, 0, 1);
    assert(!pong_gnss_xtra_poll(&g, 400) && count == 2 && asked[1] == 0xa7);
    ind_xtra_part(&g, a, 0, 2);
    assert(!pong_gnss_xtra_poll(&g, 500) && count == 3 && asked[2] == 0xa7);
    /* Last part payload length: 7 hdr + 7(t1)+5(t2)+5(t3)+(5+500)(t4)+7(t10) = 536 */
    assert(lastBytes == 536);
    ind_xtra_part(&g, a, 0, 3);
    assert(pong_gnss_xtra_poll(&g, 600) && g.xtra.parts_taken == 4 && !g.xtra_queried);
    /* Refused 0xa7 part 1 with 94 (0x5e) falls back to legacy 0x35; second refusal aborts cleanly (NamiOS) */
    assert(pong_gnss_xtra_start(&g, xbuf, 100, 700) && !pong_gnss_xtra_poll(&g, 700));
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_RESPONSE, g.txn, 0xa7); ci_tlv_u32(&b, 2, 1 | 94u << 16);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(!pong_gnss_xtra_poll(&g, 800) && g.xtra_use_legacy && g.xtra.refused == 1 && g.xtra.refused_error == 94);
    assert(!pong_gnss_xtra_poll(&g, 810) && asked[count - 1] == 0x35);
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_RESPONSE, g.txn, 0x35); ci_tlv_u32(&b, 2, 1 | 94u << 16);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(pong_gnss_xtra_poll(&g, 820) && g.xtra.refused == 2);
    g.xtra_use_legacy = false;
    /* Timeout after 5 s aborts */
    assert(pong_gnss_xtra_start(&g, xbuf, 100, 1000) && !pong_gnss_xtra_poll(&g, 1000));
    assert(!pong_gnss_xtra_poll(&g, 5999) && pong_gnss_xtra_poll(&g, 6001));
    /* Reset query state back to queried for remaining poll tests */
    g.xtra_queried = true; g.xtra_query_step = 2; g.reports = 0; g.seen = 0; g.since = 0; g.restarts = 0;
    n = report(m, 0, 1, 0x41200000);
    assert(!pong_gnss_input(&g, moved, m, n));                          /* not from the service */
    assert(pong_gnss_input(&g, a, m, n) && g.fix.valid && g.fix.version == 2 && g.fix.lat == 0x4024000000000000ull);
    assert(g.fix.lon == 0x4034000000000000ull && g.fix.has == (PongGnssSpeed | PongGnssUtc) && g.fix.utc_ms == 1700000000000ll && g.fix.satellites == 2);
    assert(pong_gnss_input(&g, a, m, report(m, 0, 2, 0x41200000)) && !g.fix.valid);          /* the rough position repeated: no satellites in it */
    assert(pong_gnss_input(&g, a, m, report(m, 2, 1, 0x41200000)) && !g.fix.valid);          /* failed */
    const uint32_t bad[] = {0, 0x7f800000, 0x7fc00000, 0xc1200000};                         /* accuracy 0, infinite, no number, negative */
    for (unsigned i = 0; i < 4; ++i) assert(pong_gnss_input(&g, a, m, report(m, 0, 1, bad[i])) && !g.fix.valid);
    n = report(m, 0, 1, 0x41200000);
    for (uint32_t cut = 0; cut < n; ++cut) {                            /* cut short: refused whole, on an exact-size heap copy */
        uint8_t *c = malloc(cut ? cut : 1);
        memcpy(c, m, cut);
        assert(!pong_gnss_input(&g, a, c, cut));
        free(c);
    }
    srand(1);
    for (int i = 0; i < 200000; ++i) {                                  /* noise in every message it reads */
        static const uint16_t ids[] = {0x24, 0x25, 0x2b, 0x21, 0x29, 0x36, 0x37, 0xa7};
        uint8_t *c = malloc(n);
        memcpy(c, m, n);
        c[0] = (uint8_t)(i & 1 ? 4 : 2); c[3] = (uint8_t)ids[i % 8];
        for (int k = 0; k < 4; ++k) c[7 + rand() % (n - 7)] = (uint8_t)rand();
        pong_gnss_input(&g, a, c, n);
        free(c);
    }
    b = (struct ci_buf){m, sizeof m, 0, 0};                              /* two satellites, one heard and tracked */
    ci_header(&b, CI_QMI_INDICATION, 0, 0x25);
    ci_u8(&b, 0x10); ci_u16(&b, 57); ci_u8(&b, 2);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t s[28] = {0x88};
        s[11] = i ? 1 : 3; s[27] = i ? 0 : 0x42;
        ci_put(&b, s, sizeof s);
    }
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(g.heard == 1 && g.tracked == 1);
    const struct PongGnssHint time = {.version = 1, .kind = 2, .utc_ms = 5, .unc_ms = 6}, place = {.version = 1, .kind = 1, .hacc = 1, .source = 3}, odd = {.version = 1, .kind = 7};
    assert(pong_gnss_hint(&g, &time) && last[3] == 0x38 && pong_gnss_hint(&g, &place) && last[3] == 0x39 && !pong_gnss_hint(&g, &odd));
    count = 0;
    pong_gnss_poll(&g, a, true, 1000); pong_gnss_poll(&g, a, false, 1012); pong_gnss_poll(&g, a, true, 1024);
    for (uint32_t t = 1100; t <= 181000; t += 100) { g.reports++; pong_gnss_poll(&g, a, false, t); }
    assert(!count && g.running);                                        /* off and on at once: the modem is not troubled */
    pong_gnss_poll(&g, a, false, 181024); pong_gnss_poll(&g, a, false, 181100);
    assert(count == 1 && asked[0] == 0x23 && !g.running && !g.fix.valid && !g.fix.lat);      /* stopped once, position forgotten */
    m[0] = 0; n = report(m, 0, 1, 0x41200000);
    assert(!pong_gnss_input(&g, a, m, n) && !g.fix.lat);                /* a late report is not kept */
    for (int i = 0; i < 6; ++i) pong_gnss_poll(&g, a, true, 0);
    pong_gnss_poll(&g, moved, true, 0);
    assert(asked[count - 1] == 0x20 && g.step == 1);                    /* the service came back elsewhere: from the start */
    const uint32_t t0 = UINT32_MAX - 3000;                              /* the clock wraps on the way */
    g = (struct PongGnss){.send = sent}; count = 0;
    for (int i = 0; i < 5; ++i) pong_gnss_poll(&g, a, true, t0);
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_RESPONSE, 5, 0x22); ci_tlv_u32(&b, 2, 1 | 3u << 16);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    assert(g.refused && count == 5);
    for (uint32_t t = 0; t <= 5000; t += 100) pong_gnss_poll(&g, a, true, t0 + t);
    assert(count == 13 && asked[5] == 0x37 && asked[6] == 0x36 && asked[7] == 0x23 && asked[12] == 0x22 &&
           g.running && !g.refused && g.restarts == 1);   /* refused: stopped and started again */
    m[0] = 0; n = report(m, 0, 2, 0x41200000);
    uint32_t base = count;
    for (uint32_t t = 5000; t < 60000; t += 100) { if (t % 1000 == 0) pong_gnss_input(&g, a, m, n); pong_gnss_poll(&g, a, true, t0 + t); }
    assert(count == base);                                              /* it reports: left alone */
    for (uint32_t t = 60000; t < 75000; t += 100) pong_gnss_poll(&g, a, true, t0 + t);
    assert(count == base + 6 && g.restarts == 2 && g.running);          /* silent for 10 s: once more */
    /* Screen-off shorter linger (60 s) */
    g = (struct PongGnss){.send = sent}; count = 0;
    for (int i = 0; i < 5; ++i) pong_gnss_poll_ex(&g, a, false, 1000, 60000);
    g.xtra_queried = true; g.xtra_query_step = 2;
    for (uint32_t t = 2000; t <= 60900; t += 1000) { g.reports++; pong_gnss_poll_ex(&g, a, false, t, 60000); }
    assert(g.running && count == 5);
    pong_gnss_poll_ex(&g, a, false, 61000, 60000);
    assert(!g.running && count == 6 && asked[5] == 0x23);
    /* 0x3a lock refused triggers one retry with NFW TLV 0x11 */
    g = (struct PongGnss){.send = sent}; count = 0;
    for (int i = 0; i < 3; ++i) pong_gnss_poll(&g, a, true, 0);
    assert(count == 3 && asked[2] == 0x3a);
    b = (struct ci_buf){m, sizeof m, 0, 0};
    ci_header(&b, CI_QMI_RESPONSE, 3, 0x3a); ci_tlv_u32(&b, 2, 1 | 48u << 16);
    pong_gnss_input(&g, a, m, (uint32_t)ci_finish(&b));
    pong_gnss_poll(&g, a, true, 100);
    assert(count == 4 && asked[3] == 0x3a && g.lock_retried && g.step == 3);
    pong_gnss_poll(&g, a, true, 200);
    assert(count == 5 && asked[4] == 0x4a);
    puts("ok");
    return 0;
}
