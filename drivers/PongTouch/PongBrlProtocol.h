/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Goodix Berlin-D (GT9916-class, DT "goodix,brl-d") SPI wire protocol for pong.
 * Independent implementation of the facts in mainline Linux
 * goodix_berlin_{core,spi}.c and NothingOSS goodix_brl_{hw,spi}.c (sm8475).
 * No Linux or XNU dependencies, so it builds on the host for tests.
 * Never writes firmware, config or flash. */
#ifndef PONG_BRL_PROTOCOL_H
#define PONG_BRL_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define PONG_BRL_WRITE_FLAG 0xf0u
#define PONG_BRL_READ_FLAG 0xf1u
/* Berlin-D: flag + BE32 address + 3 dummy 0xff bytes (Berlin-A uses 4). */
#define PONG_BRL_READ_PREFIX 8u
#define PONG_BRL_WRITE_PREFIX 5u
#define PONG_BRL_MAX_DATA 1024u
#define PONG_BRL_MAX_FRAME (PONG_BRL_READ_PREFIX + PONG_BRL_MAX_DATA)

#define PONG_BRL_BOOTOPTION 0x10000u
#define PONG_BRL_FW_VERSION 0x10014u
#define PONG_BRL_FW_VERSION_LEN 28u
#define PONG_BRL_IC_INFO 0x10070u
#define PONG_BRL_CONFIRM 0xaau

#define PONG_BRL_CONTACTS 10u
#define PONG_BRL_HEADER 8u
#define PONG_BRL_POINT 8u
/* Header + 10 points + checksum: one read covers every frame. */
#define PONG_BRL_EVENT_LEN (PONG_BRL_HEADER + PONG_BRL_CONTACTS * PONG_BRL_POINT + 2u)
/* Header + 2 points + checksum: all that one or two fingers send (Linux goodix_berlin reads this much first too). */
#define PONG_BRL_SHORT_LEN (PONG_BRL_HEADER + 2u * PONG_BRL_POINT + 2u)
#define PONG_BRL_TOUCH_EVENT 0x80u
#define PONG_BRL_REQUEST_EVENT 0x40u
#define PONG_BRL_REQUEST_RESET 0x03u

/* Returns the full transaction length, 0 on bad arguments. The data phase is
 * clocked with zeros; the caller copies rx[PONG_BRL_READ_PREFIX..]. */
static inline unsigned pong_brl_read_frame(uint8_t *tx, unsigned cap,
                                           uint32_t addr, unsigned len) {
    if (!tx || !len || len > PONG_BRL_MAX_DATA || cap < PONG_BRL_READ_PREFIX + len) return 0;
    tx[0] = PONG_BRL_READ_FLAG;
    for (unsigned i = 0; i < 4; ++i) tx[1 + i] = (uint8_t)(addr >> (24 - 8 * i));
    tx[5] = tx[6] = tx[7] = 0xff;
    memset(tx + PONG_BRL_READ_PREFIX, 0, len);
    return PONG_BRL_READ_PREFIX + len;
}

static inline unsigned pong_brl_write_frame(uint8_t *tx, unsigned cap, uint32_t addr,
                                            const uint8_t *data, unsigned len) {
    if (!tx || !data || !len || len > PONG_BRL_MAX_DATA || cap < PONG_BRL_WRITE_PREFIX + len) return 0;
    tx[0] = PONG_BRL_WRITE_FLAG;
    for (unsigned i = 0; i < 4; ++i) tx[1 + i] = (uint8_t)(addr >> (24 - 8 * i));
    memcpy(tx + PONG_BRL_WRITE_PREFIX, data, len);
    return PONG_BRL_WRITE_PREFIX + len;
}

static inline uint16_t pong_brl_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t pong_brl_le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Blocks end in the LE16 of the 8-bit sum of the preceding bytes. */
static inline bool pong_brl_checksum(const uint8_t *data, unsigned len) {
    if (!data || len < 2) return false;
    uint32_t sum = 0;
    for (unsigned i = 0; i < len - 2; ++i) sum += data[i];
    return (uint16_t)sum == pong_brl_le16(data + len - 2);
}

/* A missing/unclocked chip reads as all 00 or all ff. */
static inline bool pong_brl_blank(const uint8_t *data, unsigned len) {
    for (unsigned i = 0; i < len; ++i)
        if (data[i] != 0 && data[i] != 0xff) return false;
    return true;
}

typedef struct {
    uint32_t cmd_addr, touch_addr;
    uint16_t length, real_x, real_y;
    uint8_t drv, sen;
    char patch_pid[9];
    uint8_t patch_vid[4], sensor_id;
} PongBrlInfo;

/* fw_version: rom_pid[6] rom_vid[3] rsv patch_pid[8] patch_vid[4] rsv sensor_id rsv[2] csum. */
static inline bool pong_brl_parse_version(const uint8_t *v, unsigned len, PongBrlInfo *info) {
    if (!v || !info || len != PONG_BRL_FW_VERSION_LEN || pong_brl_blank(v, len) ||
        !pong_brl_checksum(v, len)) return false;
    memcpy(info->patch_pid, v + 10, 8);
    info->patch_pid[8] = 0;
    memcpy(info->patch_vid, v + 18, 4);
    info->sensor_id = v[23];
    return true;
}

/* ic_info: len16, version(16), feature(10), drv/sen/button/force, five
 * count-prefixed LE16 lists, then misc. Misc offsets per NothingOSS
 * goodix_ic_info_misc: cmd_addr +0, touch_data_addr +44, touch_data_head_len
 * +48, point_struct_len +50, screen_real_max_x/y +52/+54. */
static inline bool pong_brl_parse_ic_info(const uint8_t *d, unsigned len, PongBrlInfo *info) {
    if (!d || !info || len < 40 || len >= PONG_BRL_MAX_DATA || pong_brl_le16(d) != len ||
        pong_brl_blank(d, len) || !pong_brl_checksum(d, len)) return false;
    unsigned off = 2 + 16 + 10;
    const uint8_t drv = d[off], sen = d[off + 1];
    off += 4;
    for (unsigned list = 0; list < 5; ++list) {
        if (off >= len) return false;
        off += 1 + 2u * d[off];
    }
    if (off + 56 + 2 > len) return false;
    const uint8_t *misc = d + off;
    if (pong_brl_le16(misc + 48) != PONG_BRL_HEADER || pong_brl_le16(misc + 50) != PONG_BRL_POINT)
        return false;
    info->length = (uint16_t)len;
    info->drv = drv;
    info->sen = sen;
    info->cmd_addr = pong_brl_le32(misc);
    info->touch_addr = pong_brl_le32(misc + 44);
    info->real_x = pong_brl_le16(misc + 52);
    info->real_y = pong_brl_le16(misc + 54);
    return info->touch_addr != 0 && info->cmd_addr != 0;
}

/* Nothing brl_suspend(): state, ack, len=4, cmd 0x84, LE16 checksum of len+cmd. */
static const uint8_t pong_brl_sleep_cmd[6] = {0x00, 0x00, 0x04, 0x84, 0x88, 0x00};

typedef struct {
    void *context;
    /* One chip-select-held full-duplex transaction; rx may be NULL. */
    bool (*transfer)(void *, const uint8_t *tx, uint8_t *rx, unsigned len);
    void (*set_reset)(void *, bool asserted);
    void (*sleep_ms)(void *, unsigned);
} PongBrlIo;

typedef struct { bool down; uint32_t x, y; } PongBrlContact;
typedef struct {
    PongBrlContact contact[PONG_BRL_CONTACTS];
    uint32_t max_x, max_y, flip; /* panel axes from DT: 1080 x 2412 */
    uint8_t tx[PONG_BRL_MAX_FRAME], rx[PONG_BRL_MAX_FRAME];
} PongBrlState;

static inline bool pong_brl_read(const PongBrlIo *io, PongBrlState *st, uint32_t addr,
                                 uint8_t *data, unsigned len) {
    const unsigned n = pong_brl_read_frame(st->tx, sizeof(st->tx), addr, len);
    if (!n || !data || !io->transfer(io->context, st->tx, st->rx, n)) return false;
    memcpy(data, st->rx + PONG_BRL_READ_PREFIX, len);
    return true;
}

static inline bool pong_brl_write(const PongBrlIo *io, PongBrlState *st, uint32_t addr,
                                  const uint8_t *data, unsigned len) {
    const unsigned n = pong_brl_write_frame(st->tx, sizeof(st->tx), addr, data, len);
    return n && io->transfer(io->context, st->tx, NULL, n);
}

typedef enum {
    PongBrlOk, PongBrlBus, PongBrlConfirm, PongBrlVersion, PongBrlIcInfo, PongBrlAck
} PongBrlResult;

static inline const char *pong_brl_reason(PongBrlResult r) {
    switch (r) {
    case PongBrlOk: return "ready";
    case PongBrlBus: return "SPI transfer failed";
    case PongBrlConfirm: return "bootoption 0xAA echo failed (no chip or wrong SPI wiring)";
    case PongBrlVersion: return "fw version blank or bad checksum";
    case PongBrlIcInfo: return "ic_info invalid";
    case PongBrlAck: return "touch status clear failed";
    }
    return "invalid result";
}

/* Supplies must already be on. Reset pulse (brl_reset: 2 ms low), 4 ms boot,
 * device confirm, 100 ms firmware start, then version and ic_info.
 * Also the wake path: Nothing's brl_resume() is a plain reset. */
static inline PongBrlResult pong_brl_start(const PongBrlIo *io, PongBrlState *st, PongBrlInfo *info) {
    io->set_reset(io->context, true);
    io->sleep_ms(io->context, 2);
    io->set_reset(io->context, false);
    io->sleep_ms(io->context, 4);
    uint8_t want[8], got[8];
    memset(want, PONG_BRL_CONFIRM, sizeof(want));
    bool confirmed = false;
    for (unsigned i = 0; i < 3 && !confirmed; ++i) {
        if (!pong_brl_write(io, st, PONG_BRL_BOOTOPTION, want, 8) ||
            !pong_brl_read(io, st, PONG_BRL_BOOTOPTION, got, 8)) return PongBrlBus;
        confirmed = !memcmp(want, got, 8);
        if (!confirmed) io->sleep_ms(io->context, 5);
    }
    if (!confirmed) return PongBrlConfirm;
    io->sleep_ms(io->context, 100);
    uint8_t ver[PONG_BRL_FW_VERSION_LEN];
    bool ok = false;
    for (unsigned i = 0; i < 3 && !ok; ++i) {
        if (!pong_brl_read(io, st, PONG_BRL_FW_VERSION, ver, sizeof(ver))) return PongBrlBus;
        ok = pong_brl_parse_version(ver, sizeof(ver), info);
        if (!ok) io->sleep_ms(io->context, 10);
    }
    if (!ok) return PongBrlVersion;
    static uint8_t ic[PONG_BRL_MAX_DATA];
    ok = false;
    for (unsigned i = 0; i < 3 && !ok; ++i) {
        if (!pong_brl_read(io, st, PONG_BRL_IC_INFO, ic, 2)) return PongBrlBus;
        const unsigned len = pong_brl_le16(ic);
        ok = len >= 40 && len < PONG_BRL_MAX_DATA &&
             pong_brl_read(io, st, PONG_BRL_IC_INFO, ic, len) &&
             pong_brl_parse_ic_info(ic, len, info);
        if (!ok) io->sleep_ms(io->context, 5);
    }
    if (!ok) return PongBrlIcInfo;
    const uint8_t zero = 0;
    return pong_brl_write(io, st, info->touch_addr, &zero, 1) ? PongBrlOk : PongBrlAck;
}

enum { PongBrlDown = 1, PongBrlMove = 2, PongBrlUp = 3 };
typedef void (*PongBrlEmit)(void *, unsigned type, unsigned id, uint32_t x, uint32_t y);

static inline void pong_brl_release(PongBrlState *st, PongBrlEmit emit, void *ctx) {
    for (unsigned id = 0; id < PONG_BRL_CONTACTS; ++id) {
        if (!st->contact[id].down) continue;
        st->contact[id].down = false;
        emit(ctx, PongBrlUp, id, st->contact[id].x, st->contact[id].y);
    }
}

/* Panel pixels to the 0..65535 axis NativeHidInput27 expects. */
static inline uint32_t pong_brl_axis(uint32_t v, uint32_t max) {
    return v >= max ? 65535u : (uint32_t)((uint64_t)v * 65535u / max);
}

typedef enum {
    PongBrlEventIdle, PongBrlEventTouch, PongBrlEventReset, PongBrlEventOther,
    PongBrlEventBadHeader, PongBrlEventBadData
} PongBrlEvent;

/* Each touch event is a complete frame: a slot missing from it has lifted.
 * Corrupt frames change no contact; the next valid frame resynchronizes. */
static inline PongBrlEvent pong_brl_parse_event(PongBrlState *st, const uint8_t *e, unsigned len,
                                                PongBrlEmit emit, void *ctx) {
    if (!st || !e || len < PONG_BRL_EVENT_LEN || !emit || !st->max_x || !st->max_y)
        return PongBrlEventBadData;
    if (e[0] == 0) return PongBrlEventIdle;
    if (!pong_brl_checksum(e, PONG_BRL_HEADER)) return PongBrlEventBadHeader;
    PongBrlEvent result = PongBrlEventOther;
    if (e[0] & PONG_BRL_TOUCH_EVENT) {
        const unsigned n = e[2] & 0x0f;
        if (n > PONG_BRL_CONTACTS ||
            (n && !pong_brl_checksum(e + PONG_BRL_HEADER, n * PONG_BRL_POINT + 2)))
            return PongBrlEventBadData;
        bool seen[PONG_BRL_CONTACTS] = {false};
        for (unsigned i = 0; i < n; ++i) {
            const uint8_t *p = e + PONG_BRL_HEADER + i * PONG_BRL_POINT;
            const unsigned id = p[0] >> 4, type = p[0] & 0x0f;
            if (id >= PONG_BRL_CONTACTS || type == 1 || type == 3) continue; /* 1/3: stylus */
            uint32_t x = pong_brl_axis(pong_brl_le16(p + 2), st->max_x);
            uint32_t y = pong_brl_axis(pong_brl_le16(p + 4), st->max_y);
            if (st->flip & 1) x = 65535u - x;
            if (st->flip & 2) y = 65535u - y;
            PongBrlContact *c = &st->contact[id];
            seen[id] = true;
            if (!c->down) emit(ctx, PongBrlDown, id, x, y);
            else if (c->x != x || c->y != y) emit(ctx, PongBrlMove, id, x, y);
            c->down = true;
            c->x = x;
            c->y = y;
        }
        for (unsigned id = 0; id < PONG_BRL_CONTACTS; ++id) {
            PongBrlContact *c = &st->contact[id];
            if (c->down && !seen[id]) {
                c->down = false;
                emit(ctx, PongBrlUp, id, c->x, c->y);
            }
        }
        result = PongBrlEventTouch;
    }
    if ((e[0] & PONG_BRL_REQUEST_EVENT) && e[2] == PONG_BRL_REQUEST_RESET) {
        pong_brl_release(st, emit, ctx);
        result = PongBrlEventReset;
    }
    return result;
}

typedef enum { PongBrlPollIdle, PongBrlPollEvent, PongBrlPollBad, PongBrlPollBus, PongBrlPollReset } PongBrlPoll;

/* Read one frame, parse it, clear the status byte (mainline out_clear path). */
static inline PongBrlPoll pong_brl_poll(const PongBrlIo *io, PongBrlState *st, const PongBrlInfo *info,
                                        PongBrlEmit emit, void *ctx) {
    uint8_t e[PONG_BRL_EVENT_LEN] = {0};
    if (!pong_brl_read(io, st, info->touch_addr, e, PONG_BRL_SHORT_LEN) ||
        ((e[0] & PONG_BRL_TOUCH_EVENT) && (e[2] & 0x0f) > 2 &&
         !pong_brl_read(io, st, info->touch_addr, e, sizeof(e)))) {
        pong_brl_release(st, emit, ctx);
        return PongBrlPollBus;
    }
    const PongBrlEvent ev = pong_brl_parse_event(st, e, sizeof(e), emit, ctx);
    if (ev == PongBrlEventIdle) return PongBrlPollIdle;
    const uint8_t zero = 0;
    if (!pong_brl_write(io, st, info->touch_addr, &zero, 1)) return PongBrlPollBus;
    if (ev == PongBrlEventReset) return PongBrlPollReset;
    return ev == PongBrlEventBadHeader || ev == PongBrlEventBadData ? PongBrlPollBad : PongBrlPollEvent;
}

/* Screen off: firmware sleep command (DT goodix,sleep-enable). Wake = pong_brl_start. */
static inline bool pong_brl_sleep(const PongBrlIo *io, PongBrlState *st, const PongBrlInfo *info,
                                  PongBrlEmit emit, void *ctx) {
    pong_brl_release(st, emit, ctx);
    return pong_brl_write(io, st, info->cmd_addr, pong_brl_sleep_cmd, sizeof(pong_brl_sleep_cmd));
}
#endif
