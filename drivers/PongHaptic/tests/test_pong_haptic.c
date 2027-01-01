/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fake AW8692x behind a bit-level I2C slave: the driver's protocol and its bit-banged bus run unchanged. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../PongI2cGpio.h"
#include "../PongAw8692x.h"

struct Chip {
    uint8_t reg[256], ram[4096];
    unsigned ramAt;
    uint64_t now, playEnd;
    bool stuck, noAck, clockHeld;
    int badReg;            /* a register that ignores writes, or -1 */
    uint8_t faultWhilePlaying;
    unsigned goes, stops;
    /* bus */
    bool masterScl, masterSda, slaveSda, lastScl, lastSda;
    enum { Idle, Address, RegisterByte, Write, Read, Ignore } phase;
    unsigned bits; uint8_t shift, pointer, out; bool reading, ackSlot, masterNack;
};

static uint8_t chipRead(struct Chip *c, uint8_t r)
{
    if (r == AwRamData) return c->ram[c->ramAt++ & 4095];
    if (r == AwState) return c->now < c->playEnd || c->stuck ? 7 : 0;
    if (r == AwSysInt) {
        uint8_t v = c->reg[r];
        if (c->now < c->playEnd) v |= c->faultWhilePlaying;
        c->reg[r] = 0;
        return v;
    }
    return c->reg[r];
}

static unsigned playSamples(struct Chip *c)
{
    unsigned total = 0;
    for (unsigned i = 0; i < 8 && c->reg[AwWavSeq + i]; ++i) {
        const uint8_t *e = c->ram + 0x800 + 1 + 4 * (c->reg[AwWavSeq + i] - 1);
        const unsigned a = e[0] << 8 | e[1], z = e[2] << 8 | e[3], loop = c->reg[AwWavLoop + i / 2] >> (i & 1 ? 0 : 4) & 15;
        assert(loop != 15); /* never the infinite code */
        total += (z - a + 1) * (loop + 1);
    }
    return total;
}

static void chipWrite(struct Chip *c, uint8_t r, uint8_t v)
{
    if (r == AwRamAddr) c->ramAt = (c->ramAt & 0xff) | (unsigned)v << 8;
    else if (r == AwRamAddr + 1) c->ramAt = (c->ramAt & 0xff00) | v;
    if (r == AwRamData) { assert(c->reg[AwSysCtrl3] & 4); c->ram[c->ramAt++ & 4095] = v; return; }
    if (r == AwGo) {
        if (v & 1) {
            assert(!(c->reg[AwPlayCfg1] & 0x80)); /* boost off */
            assert(!(c->reg[AwPlayCfg3] & 0x10)); /* auto-boost off */
            assert(c->reg[AwGain] && c->reg[AwGain] <= 0x80);
            c->playEnd = c->now + playSamples(c) / 24 + 1;
            ++c->goes;
        }
        if (v & 2) { ++c->stops; c->playEnd = c->now; }
        return;
    }
    if (r >= 0x70 && r <= 0x79 && c->reg[AwUnlock] != 0x7d) return;
    if ((int)r != c->badReg) c->reg[r] = v;
}

static bool sda(struct Chip *c) { return c->masterSda && c->slaveSda; }

static void busEdge(struct Chip *c)
{
    const bool scl = c->masterScl && !c->clockHeld, d = sda(c);
    if (scl && c->lastScl && d != c->lastSda) {
        if (!d) { c->phase = Address; c->bits = 0; c->ackSlot = false; } /* start */
        else c->phase = Idle;                                            /* stop */
        c->slaveSda = true;
    } else if (scl && !c->lastScl && c->phase != Idle && c->phase != Ignore) {
        if (c->ackSlot) { if (c->phase == Read) c->masterNack = d; }
        else { c->shift = (uint8_t)(c->shift << 1 | d); ++c->bits; }
    } else if (!scl && c->lastScl && c->phase != Idle && c->phase != Ignore) {
        if (c->ackSlot) {
            c->ackSlot = false; c->bits = 0; c->slaveSda = true;
            if (c->phase == Address) c->phase = c->reading ? Read : RegisterByte;
            else if (c->phase == RegisterByte) c->phase = Write;
            if (c->phase == Read) {
                if (c->masterNack) { c->phase = Ignore; }
                else { c->out = chipRead(c, c->pointer); if (c->pointer != AwRamData) ++c->pointer; c->slaveSda = c->out >> 7; }
            }
        } else if (c->bits == 8) {
            c->ackSlot = true; c->slaveSda = c->phase == Read;
            if (c->phase == Address) {
                c->reading = c->shift & 1; c->masterNack = false;
                if (c->shift >> 1 != 0x5a || c->noAck) { c->phase = Ignore; c->slaveSda = true; }
            } else if (c->phase == RegisterByte) c->pointer = c->shift;
            else if (c->phase == Write) { chipWrite(c, c->pointer, c->shift); if (c->pointer != AwRamData) ++c->pointer; }
        } else if (c->phase == Read && c->bits) c->slaveSda = c->out >> (7 - c->bits) & 1;
    }
    c->lastScl = scl; c->lastSda = sda(c);
}

static void lineRelease(void *x, bool scl, bool high)
{
    struct Chip *c = x;
    if (scl) c->masterScl = high; else c->masterSda = high;
    busEdge(c);
}
static bool lineLevel(void *x, bool scl) { struct Chip *c = x; return scl ? c->masterScl && !c->clockHeld : sda(c); }
static void half(void *x) { (void)x; }

static struct PongI2c gBus;
static bool rd(void *x, uint8_t r, uint8_t *v, unsigned n) { gBus.ctx = x; return pong_i2c_transfer(&gBus, 0x5a, &r, 1, v, n); }
static bool wr(void *x, uint8_t r, const uint8_t *v, unsigned n)
{
    uint8_t b[33]; assert(n <= 32); b[0] = r; memcpy(b + 1, v, n);
    gBus.ctx = x; return pong_i2c_transfer(&gBus, 0x5a, b, n + 1, NULL, 0);
}
static void slp(void *x, unsigned ms) { ((struct Chip *)x)->now += ms; }
static uint64_t now(void *x) { return ((struct Chip *)x)->now; }

static void make(struct Chip *c, struct PongAw *h)
{
    memset(c, 0, sizeof *c);
    c->masterScl = c->masterSda = c->slaveSda = c->lastScl = c->lastSda = true;
    c->reg[AwChipId] = 0x92; c->reg[AwChipId + 1] = 0x70; c->badReg = -1;
    c->reg[AwSysInt] = 0x20;                /* latched by power-up */
    c->reg[AwPlayCfg1] = 0xd8; c->reg[AwPlayCfg3] = 0x17; /* hostile reset values: boost on */
    *h = (struct PongAw){.ctx = c, .read = rd, .write = wr, .sleepMs = slp, .nowMs = now, .f0 = 1742};
}

int main(void)
{
    static struct Chip c; struct PongAw h;
    gBus = (struct PongI2c){.release = lineRelease, .level = lineLevel, .halfBit = half};

    /* limits */
    const unsigned g = pong_aw_continuous_gain();
    const double peak = PONG_AW_VBAT_MAX_MV * 127.0 / 128 * g / 128;
    assert(peak / 1.41421356 <= PONG_AW_CONT_VRMS_MV && peak / 1.41421356 > PONG_AW_CONT_VRMS_MV * 0.95);
    assert(pong_aw_clamp_f0(1742) == 1742 && pong_aw_clamp_f0(0) == 1700 && pong_aw_clamp_f0(9000) == 1700);
    for (unsigned period = 10 * 24000 / 1819; period <= 10 * 24000 / 1581; ++period) {
        uint8_t image[PONG_AW_RAM_MAX];
        assert(pong_aw_image(image, sizeof image, period));
        int sum = 0;
        for (unsigned i = 0; i < period; ++i) { const int v = pong_aw_sine(i, period, 127); assert(v <= 127 && v >= -127); sum += v; }
        assert(abs(sum) <= (int)period);     /* no DC through the coil */
        assert(pong_aw_image(image, 5 * period + 8, period) == 0);
    }

    make(&c, &h);
    assert(!pong_aw_play(&h, 0, 255, NULL) && !c.goes);     /* not before configure */
    assert(pong_aw_configure(&h) && h.ready && h.period == 137 && !c.goes);
    assert(!(c.reg[AwPlayCfg1] & 0x80) && c.reg[AwAna11] == 0x0f && !(c.reg[AwSysCtrl3] & 4) && c.reg[AwUnlock] == 0);

    assert(pong_aw_play(&h, 0, 255, NULL) && c.goes == 1 && c.reg[AwGain] == 0x80 && playSamples(&c) == 3 * 137);
    assert(!pong_aw_play(&h, 100, 0, NULL) && c.goes == 1);
    for (unsigned ms = 1; ms <= 1000; ms += 37) {
        const uint64_t t = c.now;
        assert(pong_aw_play(&h, ms, 255, NULL));
        assert(c.reg[AwGain] == g && c.now - t <= ms + 60 && playSamples(&c) <= (ms < 12 ? 12 : ms) * 24);
        if (ms > 12) assert(playSamples(&c) + 2 * 137 > ms * 24);
    }
    { const uint64_t t = c.now; assert(pong_aw_play(&h, 60000, 9999, NULL) && c.now - t <= 1060); } /* clamped */
    { const uint32_t cancel = 1; const uint64_t t = c.now; const unsigned s = c.stops;
      assert(pong_aw_play(&h, 1000, 128, &cancel) && c.now - t < 40 && c.stops == s + 1); }

    c.faultWhilePlaying = 0x04;                              /* over-current */
    assert(!pong_aw_play(&h, 200, 255, NULL) && h.dead && h.faults == 0x04);
    c.faultWhilePlaying = 0;
    { const unsigned n = c.goes; assert(!pong_aw_play(&h, 0, 255, NULL) && c.goes == n); } /* latched */

    make(&c, &h); assert(pong_aw_configure(&h)); c.stuck = true;
    assert(!pong_aw_play(&h, 50, 255, NULL) && h.dead);      /* never reaches standby */
    make(&c, &h); c.badReg = AwPlayCfg1; assert(!pong_aw_configure(&h) && h.failedReg == AwPlayCfg1);
    make(&c, &h); c.badReg = AwGain; assert(pong_aw_configure(&h) && !pong_aw_play(&h, 0, 255, NULL) && !c.goes && h.dead);
    make(&c, &h); c.reg[AwChipId] = 0x12; assert(!pong_aw_configure(&h));
    make(&c, &h); c.noAck = true; assert(!pong_aw_configure(&h));
    make(&c, &h); c.clockHeld = true; assert(!pong_aw_configure(&h)); /* bounded, not a hang */
    puts("PongHaptic host tests: PASS");
    return 0;
}
