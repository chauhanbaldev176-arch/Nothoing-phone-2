/* Host test: clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -I.. test_pong_brl.c */
#include <assert.h>
#include <stdio.h>
#include "../PongBrlProtocol.h"

/* Fake Berlin-D: registers 0x10000..0x1ffff behind the real SPI framing. */
static uint8_t mem[0x10000];
static unsigned resets, transfers, longest, fail_after = ~0u;
static bool in_reset;

static uint8_t *reg(uint32_t a) { assert(a >= 0x10000 && a < 0x20000); return mem + (a - 0x10000); }

static bool fake_transfer(void *ctx, const uint8_t *tx, uint8_t *rx, unsigned len) {
    (void)ctx;
    if (transfers++ >= fail_after) return false;
    if (len > longest) longest = len;
    assert(!in_reset && len >= 5);
    const uint32_t a = (uint32_t)tx[1] << 24 | tx[2] << 16 | tx[3] << 8 | tx[4];
    if (tx[0] == PONG_BRL_WRITE_FLAG) {
        assert(!rx);
        memcpy(reg(a), tx + 5, len - 5);
    } else {
        assert(tx[0] == PONG_BRL_READ_FLAG && rx && len > 8);
        assert(tx[5] == 0xff && tx[6] == 0xff && tx[7] == 0xff); /* brl-d: 3 dummy bytes */
        memset(rx, 0xee, 8);
        memcpy(rx + 8, reg(a), len - 8);
        /* bootoption only echoes when written with AA: model the confirm path. */
    }
    return true;
}
static void fake_reset(void *ctx, bool asserted) { (void)ctx; if (asserted) ++resets; in_reset = asserted; }
static void fake_sleep(void *ctx, unsigned ms) { (void)ctx; (void)ms; }
static const PongBrlIo io = {NULL, fake_transfer, fake_reset, fake_sleep};

static void put_sum(uint8_t *d, unsigned len) { /* fill last 2 bytes */
    uint32_t s = 0;
    for (unsigned i = 0; i < len - 2; ++i) s += d[i];
    d[len - 2] = (uint8_t)s;
    d[len - 1] = (uint8_t)(s >> 8);
}
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

#define TOUCH_ADDR 0x10308u
#define CMD_ADDR 0x10174u

static unsigned build_ic_info(uint8_t *d) {
    memset(d, 0, 400);
    unsigned off = 2 + 16 + 10;
    d[off] = 18; d[off + 1] = 40; /* drv, sen */
    off += 4;
    const uint8_t counts[5] = {2, 3, 0, 1, 0};
    for (int i = 0; i < 5; ++i) { d[off] = counts[i]; off += 1 + 2u * counts[i]; }
    uint8_t *misc = d + off;
    put32(misc, CMD_ADDR);
    put32(misc + 44, TOUCH_ADDR);
    put16(misc + 48, 8);
    put16(misc + 50, 8);
    put16(misc + 52, 1080);
    put16(misc + 54, 2412);
    const unsigned len = off + 120;
    put16(d, (uint16_t)len);
    d[5] = 0x42; /* some non-blank version bytes */
    put_sum(d, len);
    return len;
}

static void setup_chip(void) {
    memset(mem, 0, sizeof(mem));
    uint8_t *v = reg(PONG_BRL_FW_VERSION);
    memcpy(v, "BERLIN", 6);
    memcpy(v + 10, "GT9916S1", 8);
    v[18] = 1; v[19] = 2; v[20] = 3; v[21] = 4; v[23] = 7;
    put_sum(v, PONG_BRL_FW_VERSION_LEN);
    build_ic_info(reg(PONG_BRL_IC_INFO));
    reg(TOUCH_ADDR)[0] = 0x80; /* stale status the start must clear */
}

/* Recorded emits. */
static struct { unsigned type, id; uint32_t x, y; } ev[64];
static unsigned nev;
static void emit(void *ctx, unsigned type, unsigned id, uint32_t x, uint32_t y) {
    (void)ctx;
    assert(nev < 64);
    ev[nev].type = type; ev[nev].id = id; ev[nev].x = x; ev[nev].y = y;
    ++nev;
}

static void frame(uint8_t *e, uint8_t status, uint8_t req, unsigned n, const uint16_t pts[][3]) {
    memset(e, 0, PONG_BRL_EVENT_LEN);
    e[0] = status;
    e[2] = req;
    put_sum(e, 8);
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *p = e + 8 + 8 * i;
        p[0] = (uint8_t)(pts[i][0]); /* id<<4 | type */
        put16(p + 2, pts[i][1]);
        put16(p + 4, pts[i][2]);
        put16(p + 6, 30);
    }
    if (n) put_sum(e + 8, n * 8 + 2);
}

static PongBrlState st;

static void test_frames(void) {
    uint8_t tx[64];
    assert(pong_brl_read_frame(tx, sizeof(tx), 0x00010308u, 4) == 12);
    const uint8_t want_r[12] = {0xf1, 0x00, 0x01, 0x03, 0x08, 0xff, 0xff, 0xff, 0, 0, 0, 0};
    assert(!memcmp(tx, want_r, 12));
    const uint8_t d[2] = {0x12, 0x34};
    assert(pong_brl_write_frame(tx, sizeof(tx), 0xa1b2c3d4u, d, 2) == 7);
    const uint8_t want_w[7] = {0xf0, 0xa1, 0xb2, 0xc3, 0xd4, 0x12, 0x34};
    assert(!memcmp(tx, want_w, 7));
    assert(!pong_brl_read_frame(tx, sizeof(tx), 0, 57)); /* exceeds cap */
    assert(!pong_brl_read_frame(tx, sizeof(tx), 0, 0));
    assert(!pong_brl_write_frame(tx, sizeof(tx), 0, d, 0));
    /* The vendor sleep command carries a valid checksum over len+cmd. */
    assert(pong_brl_checksum(pong_brl_sleep_cmd + 2, 4));
}

static void test_parse(void) {
    memset(&st, 0, sizeof(st));
    st.max_x = 1080; st.max_y = 2412;
    uint8_t e[PONG_BRL_EVENT_LEN];
    const uint16_t three[3][3] = {{0x00, 0, 0}, {0x10, 540, 1206}, {0x90, 1079, 2411}};
    frame(e, 0x80, 3, 3, three);
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventTouch);
    assert(nev == 3 && ev[0].type == PongBrlDown && ev[0].id == 0 && ev[0].x == 0 && ev[0].y == 0);
    assert(ev[1].id == 1 && ev[1].x == 32767 && ev[1].y == 32767);
    assert(ev[2].id == 9 && ev[2].x == 65474 && ev[2].y == 65507);

    /* Finger 1 moves, finger 0 lifts, finger 9 unchanged; a stylus point is ignored. */
    const uint16_t two[3][3] = {{0x13, 100, 100}, {0x16, 1080, 2412}, {0x90, 1079, 2411}};
    frame(e, 0x80, 3, 3, two);
    e[8] = 0x13; /* id1 stylus */
    e[16] = 0x10; /* id1 finger at 1080x2412 (clamps) */
    put_sum(e + 8, 3 * 8 + 2);
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventTouch);
    assert(nev == 2 && ev[0].type == PongBrlMove && ev[0].id == 1 && ev[0].x == 65535 && ev[0].y == 65535);
    assert(ev[1].type == PongBrlUp && ev[1].id == 0);

    /* Bad point checksum: no change. Bad header: no change. */
    frame(e, 0x80, 1, 1, three);
    e[8 + 8] ^= 1;
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventBadData && nev == 0);
    frame(e, 0x80, 1, 1, three);
    e[7] ^= 1;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventBadHeader && nev == 0);
    frame(e, 0x80, 11, 0, NULL); /* count > 10 */
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventBadData && nev == 0);

    /* Idle status byte. */
    memset(e, 0, sizeof(e));
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventIdle);

    /* All up: touch event with zero points. */
    frame(e, 0x80, 0, 0, NULL);
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventTouch);
    assert(nev == 2 && ev[0].type == PongBrlUp && ev[1].type == PongBrlUp);
    assert(!st.contact[1].down && !st.contact[9].down);

    /* Ten fingers, then a reset request releases them all. */
    uint16_t ten[10][3];
    for (unsigned i = 0; i < 10; ++i) { ten[i][0] = (uint16_t)(i << 4); ten[i][1] = (uint16_t)(i * 100); ten[i][2] = (uint16_t)(i * 200); }
    frame(e, 0x80, 10, 10, ten);
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventTouch && nev == 10);
    frame(e, 0x40, PONG_BRL_REQUEST_RESET, 0, NULL);
    nev = 0;
    assert(pong_brl_parse_event(&st, e, sizeof(e), emit, NULL) == PongBrlEventReset && nev == 10);

    /* Flip both axes. */
    memset(&st.contact, 0, sizeof(st.contact));
    st.flip = 3;
    const uint16_t one[1][3] = {{0x20, 0, 0}};
    frame(e, 0x80, 1, 1, one);
    nev = 0;
    pong_brl_parse_event(&st, e, sizeof(e), emit, NULL);
    assert(nev == 1 && ev[0].x == 65535 && ev[0].y == 65535);
    st.flip = 0;
}

static void test_ic_info(void) {
    uint8_t d[400];
    PongBrlInfo info;
    const unsigned len = build_ic_info(d);
    assert(pong_brl_parse_ic_info(d, len, &info));
    assert(info.touch_addr == TOUCH_ADDR && info.cmd_addr == CMD_ADDR);
    assert(info.real_x == 1080 && info.real_y == 2412 && info.drv == 18 && info.sen == 40);
    d[10] ^= 1;
    assert(!pong_brl_parse_ic_info(d, len, &info)); /* checksum */
    d[10] ^= 1;
    assert(!pong_brl_parse_ic_info(d, len - 2, &info)); /* length field mismatch */
    memset(d, 0xff, sizeof(d));
    assert(!pong_brl_parse_ic_info(d, 200, &info));
}

static void test_start_poll_sleep(void) {
    PongBrlInfo info;
    memset(&st, 0, sizeof(st));
    st.max_x = 1080; st.max_y = 2412;
    setup_chip();
    resets = 0;
    assert(pong_brl_start(&io, &st, &info) == PongBrlOk);
    assert(resets == 1 && !in_reset);
    assert(!strcmp(info.patch_pid, "GT9916S1") && info.sensor_id == 7 && info.patch_vid[3] == 4);
    assert(info.touch_addr == TOUCH_ADDR && reg(TOUCH_ADDR)[0] == 0);
    assert(!memcmp(reg(PONG_BRL_BOOTOPTION), "\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa", 8));

    /* Blank bus: confirm fails, then version garbage fails. */
    PongBrlInfo bad;
    setup_chip();
    memset(reg(PONG_BRL_FW_VERSION), 0xff, PONG_BRL_FW_VERSION_LEN);
    assert(pong_brl_start(&io, &st, &bad) == PongBrlVersion);

    /* Poll: idle, then a two-finger frame is consumed and the status cleared. */
    setup_chip();
    reg(TOUCH_ADDR)[0] = 0;
    nev = 0;
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollIdle && nev == 0);
    const uint16_t two[2][3] = {{0x00, 10, 20}, {0x50, 30, 40}};
    frame(reg(TOUCH_ADDR), 0x80, 2, 2, two);
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollEvent && nev == 2);
    assert(reg(TOUCH_ADDR)[0] == 0 && st.contact[5].down);

    /* One or two fingers take one short read, more fingers a second, whole one. */
    transfers = 0; longest = 0;
    frame(reg(TOUCH_ADDR), 0x80, 2, 2, two);
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollEvent && transfers == 2);
    assert(longest == PONG_BRL_READ_PREFIX + PONG_BRL_SHORT_LEN);
    const uint16_t three[3][3] = {{0x00, 10, 20}, {0x50, 30, 40}, {0x90, 50, 60}};
    transfers = 0;
    frame(reg(TOUCH_ADDR), 0x80, 3, 3, three);
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollEvent && transfers == 3 && st.contact[9].down);
    frame(reg(TOUCH_ADDR), 0x80, 2, 2, two);
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollEvent && !st.contact[9].down);

    /* Bus failure releases held contacts. */
    transfers = 0; fail_after = 0; nev = 0;
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollBus && nev == 2);
    fail_after = ~0u;

    /* Sleep writes the vendor command to cmd_addr. */
    frame(reg(TOUCH_ADDR), 0x80, 1, 1, two);
    assert(pong_brl_poll(&io, &st, &info, emit, NULL) == PongBrlPollEvent);
    nev = 0;
    assert(pong_brl_sleep(&io, &st, &info, emit, NULL) && nev == 1 && ev[0].type == PongBrlUp);
    assert(!memcmp(reg(CMD_ADDR), pong_brl_sleep_cmd, 6));
}

int main(void) {
    test_frames();
    test_parse();
    test_ic_info();
    test_start_poll_sleep();
    puts("pong_brl: all tests passed");
    return 0;
}
