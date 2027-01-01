/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bit-banged I2C master on two open-drain lines, about 100 kHz. A line is only ever driven low or let go.
 * No XNU dependency: the pin access comes from the caller, so the host tests run this exact code. */
#ifndef PONG_I2C_GPIO_H
#define PONG_I2C_GPIO_H
#include <stdbool.h>
#include <stdint.h>

struct PongI2c {
    void *ctx;
    void (*release)(void *ctx, bool scl, bool high); /* high: input with pull-up; low: drive 0 */
    bool (*level)(void *ctx, bool scl);
    void (*halfBit)(void *ctx);
    bool failed; /* the clock stayed low: the rest of the transaction is void */
};

static inline void pong_i2c_clock_high(struct PongI2c *b)
{
    b->release(b->ctx, true, true);
    for (unsigned i = 0; !b->level(b->ctx, true); ++i) { /* clock stretching */
        if (i == 200) { b->failed = true; return; }
        b->halfBit(b->ctx);
    }
    b->halfBit(b->ctx);
}

static inline void pong_i2c_start(struct PongI2c *b)
{
    b->release(b->ctx, false, true);
    b->halfBit(b->ctx);
    pong_i2c_clock_high(b);
    b->release(b->ctx, false, false);
    b->halfBit(b->ctx);
    b->release(b->ctx, true, false);
    b->halfBit(b->ctx);
}

static inline void pong_i2c_stop(struct PongI2c *b)
{
    b->release(b->ctx, false, false);
    b->halfBit(b->ctx);
    pong_i2c_clock_high(b);
    b->release(b->ctx, false, true);
    b->halfBit(b->ctx);
}

static inline bool pong_i2c_bit(struct PongI2c *b, bool out)
{
    b->release(b->ctx, false, out);
    b->halfBit(b->ctx);
    pong_i2c_clock_high(b);
    const bool in = b->level(b->ctx, false);
    b->release(b->ctx, true, false);
    b->halfBit(b->ctx);
    return in;
}

static inline bool pong_i2c_put(struct PongI2c *b, uint8_t v)
{
    for (int i = 7; i >= 0; --i) (void)pong_i2c_bit(b, (v >> i) & 1);
    return !pong_i2c_bit(b, true) && !b->failed;
}

/* Writes tx, then (when rn != 0) a repeated start and rn bytes in. True when every byte was acknowledged. */
static inline bool pong_i2c_transfer(struct PongI2c *b, uint8_t address, const uint8_t *tx, unsigned tn, uint8_t *rx, unsigned rn)
{
    b->failed = false;
    b->release(b->ctx, false, true);
    b->release(b->ctx, true, true);
    b->halfBit(b->ctx);
    if (!b->level(b->ctx, false) || !b->level(b->ctx, true)) return false; /* bus not idle */
    pong_i2c_start(b);
    bool ok = pong_i2c_put(b, (uint8_t)(address << 1));
    for (unsigned i = 0; ok && i < tn; ++i) ok = pong_i2c_put(b, tx[i]);
    if (ok && rn) {
        pong_i2c_start(b);
        ok = pong_i2c_put(b, (uint8_t)(address << 1 | 1));
        for (unsigned i = 0; ok && i < rn; ++i) {
            uint8_t v = 0;
            for (unsigned k = 0; k < 8; ++k) v = (uint8_t)(v << 1 | pong_i2c_bit(b, true));
            (void)pong_i2c_bit(b, i + 1 == rn); /* ACK all but the last */
            rx[i] = v;
        }
    }
    pong_i2c_stop(b);
    return ok && !b->failed;
}
#endif
