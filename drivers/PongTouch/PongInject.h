// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// "tap X Y [MS]" and "swipe X0 Y0 X1 Y1 MS" in panel pixels, and the points of the touch they stand for.
struct PongInject {uint32_t x0, y0, x1, y1, ms;};
static inline bool pong_inject_parse(const char *s, uint32_t width, uint32_t height, PongInject *out) {
    uint32_t v[5] = {}; unsigned n = 0;
    const char *tap = "tap", *swipe = "swipe", *word = *s == 't' ? tap : swipe;
    while (*word) if (*s++ != *word++) return false;
    const bool isTap = word == tap + 3;
    while (*s) {
        if (*s++ != ' ' || n == 5 || *s < '0' || *s > '9') return false;
        while (*s >= '0' && *s <= '9') {v[n] = v[n] * 10 + uint32_t(*s++ - '0'); if (v[n] > 9999) return false;}
        ++n;
    }
    if (isTap ? n < 2 || n > 3 : n != 5) return false;
    *out = isTap ? PongInject{v[0], v[1], v[0], v[1], n == 3 ? v[2] : 80} : PongInject{v[0], v[1], v[2], v[3], v[4]};
    return out->x0 < width && out->x1 < width && out->y0 < height && out->y1 < height && out->ms <= 3000;
}
// Point number i of steps, in the 0..65535 units the panel's driver reports.
static inline void pong_inject_point(const PongInject *g, unsigned i, unsigned steps, uint32_t width, uint32_t height, uint32_t *x, uint32_t *y) {
    const int64_t px = int64_t(g->x0) + (int64_t(g->x1) - g->x0) * i / steps, py = int64_t(g->y0) + (int64_t(g->y1) - g->y0) * i / steps;
    *x = uint32_t(px * 65535 / (width - 1)); *y = uint32_t(py * 65535 / (height - 1));
}
