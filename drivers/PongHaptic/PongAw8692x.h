/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Awinic AW8692x linear-motor driver (Android "haptic_hv"): register protocol and drive limits, no XNU dependency.
 * Register facts: Linux drivers/input/misc/aw86927.c and NothingOSS sm8475 drivers/misc/haptic_hv (facts only, no
 * code taken). The limits come from pong's live FDT, /soc/.../i2c@88c000/haptic@5a.
 *
 * Safety model:
 *  - The chip's boost converter is never enabled. The motor sees at most the battery voltage (4.5 V full), half of
 *    the 9 V the FDT allows (aw8692x_bst_vol_default) and Android uses for short effects.
 *  - A click is three motor periods (~18 ms). Anything longer is held to the FDT's continuous rating
 *    (aw8692x_cont_lra_vrms = 1000 mV RMS) computed at a full battery.
 *  - A buzz is a finite number of waveform repeats in the chip's own sequencer, so it ends by itself even if the
 *    kernel stops running. The infinite-loop code (15) is never written.
 *  - Every configuration write is read back. A mismatch, a missing acknowledge or a fault flag latches `dead`; the
 *    owner then holds the chip in reset. */
#ifndef PONG_AW8692X_H
#define PONG_AW8692X_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    AwSysInt = 0x02, AwPlayCfg1 = 0x06, AwGain = 0x07, AwPlayCfg3 = 0x08, AwGo = 0x09, AwWavSeq = 0x0a, AwWavLoop = 0x12,
    AwBaseH = 0x2d, AwBaseL = 0x2e, AwState = 0x3f, AwRamAddr = 0x40, AwRamData = 0x42, AwSysCtrl3 = 0x45, AwSysCtrl4 = 0x46,
    AwPwmCfg1 = 0x48, AwPwmCfg3 = 0x4a, AwPwmCfg4 = 0x4b, AwVbatCtrl = 0x4c, AwChipId = 0x57, AwUnlock = 0x5b,
    AwAna11 = 0x70, AwAna12 = 0x71, AwAna15 = 0x74, AwAna16 = 0x75, AwTrimLra = 0x79,
};

#define PONG_AW_FAULTS 0xe6u          /* boost short, boost over-voltage, under-voltage, over-current, over-temperature */
#define PONG_AW_RAM_BASE 0x0800u
#define PONG_AW_F0_DEFAULT 1700u      /* FDT f0_pre, 0.1 Hz */
#define PONG_AW_F0_PERCENT 7u         /* FDT f0_cali_percent */
#define PONG_AW_CONT_VRMS_MV 1000u    /* FDT aw8692x_cont_lra_vrms */
#define PONG_AW_VBAT_MAX_MV 4500u     /* phone-facts power_supply VOLTAGE_MAX */
#define PONG_AW_GAIN_UNITY 0x80u
#define PONG_AW_MAX_MS 1000u
#define PONG_AW_RATE_HZ 24000u
#define PONG_AW_PEAK 127u
#define PONG_AW_RAM_MAX 1024u

struct PongAw {
    void *ctx;
    bool (*read)(void *ctx, uint8_t reg, uint8_t *v, unsigned n);
    bool (*write)(void *ctx, uint8_t reg, const uint8_t *v, unsigned n);
    void (*sleepMs)(void *ctx, unsigned ms);
    uint64_t (*nowMs)(void *ctx);
    uint32_t f0;          /* 0.1 Hz; set before pong_aw_configure */
    uint16_t chipId;
    unsigned period;      /* samples per motor period */
    uint8_t faults;       /* the fault flags that killed the chip */
    uint8_t failedReg;
    bool ready, dead;
};

/* Highest gain for a continuous sine: peak = sqrt(2) * Vrms, and output = VBAT * sample/128 * gain/128. */
static inline uint8_t pong_aw_continuous_gain(void)
{
    return (uint8_t)((uint64_t)PONG_AW_CONT_VRMS_MV * 1414 * 128 * 128 / (1000ull * PONG_AW_VBAT_MAX_MV * PONG_AW_PEAK));
}

static inline uint32_t pong_aw_clamp_f0(uint32_t f0)
{
    const uint32_t span = PONG_AW_F0_DEFAULT * PONG_AW_F0_PERCENT / 100;
    return f0 < PONG_AW_F0_DEFAULT - span || f0 > PONG_AW_F0_DEFAULT + span ? PONG_AW_F0_DEFAULT : f0;
}

/* Sine by Bhaskara's approximation (within 0.2 %), amplitude in sample units. */
static inline int8_t pong_aw_sine(unsigned i, unsigned period, int amplitude)
{
    const bool negative = 2 * i >= period;
    const int64_t half = period, x = negative ? 2 * (int64_t)i - half : 2 * (int64_t)i, p = x * (half - x);
    const int v = (int)(16 * p * amplitude / (5 * half * half - 4 * p));
    return (int8_t)(negative ? -v : v);
}

/* RAM image: version, {start, end} per waveform (big endian, end inclusive), samples.
 * 1 = click: two periods, then one of opposite phase at half strength to brake. 2 = two periods, for repeating. */
static inline unsigned pong_aw_image(uint8_t *out, unsigned capacity, unsigned period)
{
    const unsigned header = 1 + 2 * 4, click = 3 * period, buzz = 2 * period, total = header + click + buzz;
    if (!period || total > capacity) return 0;
    const unsigned at[4] = {PONG_AW_RAM_BASE + header, PONG_AW_RAM_BASE + header + click - 1,
                            PONG_AW_RAM_BASE + header + click, PONG_AW_RAM_BASE + total - 1};
    out[0] = 1;
    for (unsigned i = 0; i < 4; ++i) { out[1 + 2 * i] = (uint8_t)(at[i] >> 8); out[2 + 2 * i] = (uint8_t)at[i]; }
    for (unsigned i = 0; i < click; ++i)
        out[header + i] = (uint8_t)pong_aw_sine(i % period, period, i < 2 * period ? (int)PONG_AW_PEAK : -(int)PONG_AW_PEAK / 2);
    for (unsigned i = 0; i < buzz; ++i) out[header + click + i] = (uint8_t)pong_aw_sine(i % period, period, (int)PONG_AW_PEAK);
    return total;
}

static inline bool pong_aw_die(struct PongAw *h, uint8_t reg)
{
    if (!h->dead) h->failedReg = reg;
    h->dead = true;
    h->ready = false;
    return false;
}

static inline bool pong_aw_bits(struct PongAw *h, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t v = 0;
    if (h->dead) return false;
    if (mask != 0xff && !h->read(h->ctx, reg, &v, 1)) return pong_aw_die(h, reg);
    v = (uint8_t)((v & ~mask) | (value & mask));
    uint8_t seen = 0;
    if (!h->write(h->ctx, reg, &v, 1) || !h->read(h->ctx, reg, &seen, 1) || ((seen ^ v) & mask)) return pong_aw_die(h, reg);
    return true;
}

static inline bool pong_aw_healthy(struct PongAw *h)
{
    uint8_t flags = 0;
    if (h->dead) return false;
    if (!h->read(h->ctx, AwSysInt, &flags, 1)) return pong_aw_die(h, AwSysInt);
    if (flags & PONG_AW_FAULTS) { h->faults = flags; return pong_aw_die(h, AwSysInt); }
    return true;
}

/* 1 standby, 0 still active at the deadline, -1 bus failure. */
static inline int pong_aw_wait_standby(struct PongAw *h, unsigned ms)
{
    const uint64_t end = h->nowMs(h->ctx) + ms;
    for (;;) {
        uint8_t state = 0xff;
        if (!h->read(h->ctx, AwState, &state, 1)) { (void)pong_aw_die(h, AwState); return -1; }
        if (!(state & 0x0f)) return 1;
        if (h->nowMs(h->ctx) >= end) return 0;
        h->sleepMs(h->ctx, 2);
    }
}

static inline bool pong_aw_stop(struct PongAw *h)
{
    const uint8_t stop = 2;
    if (h->dead) return false;
    if (!h->write(h->ctx, AwGo, &stop, 1)) return pong_aw_die(h, AwGo);
    if (pong_aw_wait_standby(h, 60) == 1) return true;
    return pong_aw_die(h, AwState); /* it will not stop: the owner pulls reset */
}

static inline bool pong_aw_identify(struct PongAw *h)
{
    uint8_t id[2] = {0, 0};
    if (!h->read(h->ctx, AwChipId, id, 2)) return pong_aw_die(h, AwChipId);
    h->chipId = (uint16_t)(id[0] << 8 | id[1]);
    /* The four parts NothingOSS drives with this register map. */
    if (h->chipId != 0x9250 && h->chipId != 0x9260 && h->chipId != 0x9270 && h->chipId != 0x9280) return pong_aw_die(h, AwChipId);
    return true;
}

static inline bool pong_aw_load(struct PongAw *h)
{
    uint8_t image[PONG_AW_RAM_MAX], back[32];
    h->period = 10 * PONG_AW_RATE_HZ / h->f0;
    const unsigned n = pong_aw_image(image, sizeof image, h->period);
    const uint8_t base[2] = {PONG_AW_RAM_BASE >> 8, PONG_AW_RAM_BASE & 0xff};
    if (!n) return pong_aw_die(h, AwRamData);
    if (pong_aw_wait_standby(h, 250) != 1 || !pong_aw_bits(h, AwSysCtrl3, 1u << 2, 1u << 2)) return pong_aw_die(h, AwSysCtrl3);
    h->sleepMs(h->ctx, 2);
    if (!pong_aw_bits(h, AwBaseH, 0x0f, base[0]) || !pong_aw_bits(h, AwBaseL, 0xff, base[1])) return false;
    if (!h->write(h->ctx, AwRamAddr, base, 2)) return pong_aw_die(h, AwRamAddr);
    for (unsigned at = 0; at < n; at += 32)
        if (!h->write(h->ctx, AwRamData, image + at, n - at < 32 ? n - at : 32)) return pong_aw_die(h, AwRamData);
    if (!h->write(h->ctx, AwRamAddr, base, 2)) return pong_aw_die(h, AwRamAddr);
    for (unsigned at = 0; at < n; at += 32) {
        const unsigned k = n - at < 32 ? n - at : 32;
        if (!h->read(h->ctx, AwRamData, back, k) || memcmp(back, image + at, k)) return pong_aw_die(h, AwRamData);
    }
    return pong_aw_bits(h, AwSysCtrl3, 1u << 2, 0);
}

/* After the owner released reset. Nothing moves. */
static inline bool pong_aw_configure(struct PongAw *h)
{
    static const uint8_t digital[][3] = {
        {AwSysCtrl4, 0x61, 0x01},  /* 24 kHz samples; aw8692x_gain_bypass = 1: the gain register is applied as it is */
        {AwPlayCfg1, 0xff, 0x28},  /* boost bypassed; its (unused) voltage at the vendor's minimum, 6 V */
        {AwPlayCfg3, 0x17, 0x00},  /* no auto-boost, no closed-loop brake, play from RAM */
        {AwVbatCtrl, 0x40, 0x00},  /* no hardware gain compensation */
        {AwPwmCfg1, 0x80, 0x00},
        {AwPwmCfg3, 0xff, 0xbf},   /* the chip's own output protection, vendor defaults */
        {AwPwmCfg4, 0xff, 0x32},
    };
    static const uint8_t analog[][3] = {
        {AwAna11, 0xff, 0x0f}, {AwAna12, 0x80, 0x80}, {AwAna15, 0x80, 0x80}, {AwAna16, 0x10, 0x00},
        {AwTrimLra, 0x3f, 0x00},   /* no trim: the waveform is generated at the motor's f0 instead */
    };
    const uint8_t open = 0x7d, closed = 0;
    uint8_t stale = 0;
    if (!pong_aw_identify(h)) return false;
    if (!h->read(h->ctx, AwSysInt, &stale, 1)) return pong_aw_die(h, AwSysInt); /* drop flags latched by the power-up */
    h->f0 = pong_aw_clamp_f0(h->f0);
    for (unsigned i = 0; i < sizeof digital / sizeof *digital; ++i)
        if (!pong_aw_bits(h, digital[i][0], digital[i][1], digital[i][2])) return false;
    if (!h->write(h->ctx, AwUnlock, &open, 1)) return pong_aw_die(h, AwUnlock);
    for (unsigned i = 0; i < sizeof analog / sizeof *analog; ++i)
        if (!pong_aw_bits(h, analog[i][0], analog[i][1], analog[i][2])) return false;
    if (!h->write(h->ctx, AwUnlock, &closed, 1)) return pong_aw_die(h, AwUnlock);
    if (!pong_aw_load(h) || !pong_aw_healthy(h)) return false;
    h->ready = true;
    return true;
}

/* ms == 0: one click. Otherwise a buzz of about ms. strength 1..255. Blocks until the motor rests; *cancel ends it early. */
static inline bool pong_aw_play(struct PongAw *h, unsigned ms, unsigned strength, const volatile uint32_t *cancel)
{
    if (!h->ready || !strength) return false;
    if (strength > 255) strength = 255;
    if (ms > PONG_AW_MAX_MS) ms = PONG_AW_MAX_MS;
    const unsigned top = ms ? pong_aw_continuous_gain() : PONG_AW_GAIN_UNITY;
    const uint8_t gain = (uint8_t)((top * strength + 254) / 255);
    uint8_t seq[8] = {1}, loop[4] = {0};
    if (ms) {
        /* A loop code n plays a slot n + 1 times; 14 is the largest finite one. */
        unsigned plays = ms * (PONG_AW_RATE_HZ / 1000) / (2 * h->period);
        if (!plays) plays = 1;
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned k = plays > 15 ? 15 : plays;
            seq[i] = k ? 2 : 0;
            if (k) loop[i / 2] |= (uint8_t)((k - 1) << (i & 1 ? 0 : 4));
            plays -= k;
        }
    }
    const int idle = pong_aw_wait_standby(h, 0);
    if (idle < 0 || (!idle && !pong_aw_stop(h)) || !pong_aw_healthy(h)) return false;
    if (!pong_aw_bits(h, AwPlayCfg1, 0x80, 0) || !pong_aw_bits(h, AwPlayCfg3, 0x17, 0) || !pong_aw_bits(h, AwGain, 0xff, gain)) return false;
    for (unsigned i = 0; i < 8; ++i) if (!pong_aw_bits(h, (uint8_t)(AwWavSeq + i), 0xff, seq[i])) return false;
    for (unsigned i = 0; i < 4; ++i) if (!pong_aw_bits(h, (uint8_t)(AwWavLoop + i), 0xff, loop[i])) return false;
    const uint8_t go = 1;
    if (!h->write(h->ctx, AwGo, &go, 1)) return pong_aw_die(h, AwGo);
    const uint64_t end = h->nowMs(h->ctx) + (ms ? ms : 20) + 40;
    h->sleepMs(h->ctx, 3);
    for (;;) {
        const int rest = pong_aw_wait_standby(h, 10);
        if (rest < 0 || !pong_aw_healthy(h)) return false;
        if (rest) return true;
        if ((cancel && __atomic_load_n(cancel, __ATOMIC_ACQUIRE)) || h->nowMs(h->ctx) >= end) return pong_aw_stop(h);
    }
}
#endif
