// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// The Unix time iOS starts with; 0: leave the calendar alone. `epoch` is when the boot image was made: the time is later than that.
// `rtc` is the PMIC's seconds counter and `offset` what Android adds to it. The counter restarts when the battery was empty, so a
// sum before `epoch`, or ten years after it, is not believed.
static inline uint64_t pong_clock_start(uint64_t epoch, uint32_t rtc, uint64_t offset)
{
    if (epoch < 1735689600ULL || epoch > 4102444800ULL) return 0; // 2025 to 2100
    const uint64_t now = offset + rtc;
    return offset && rtc && offset <= 4102444800ULL && now >= epoch && now - epoch < 315360000ULL ? now : epoch;
}
