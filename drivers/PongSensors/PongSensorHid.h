/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Hub samples -> HID input reports that iOS's own HID event driver decodes (HID Sensor page). No XNU dependency, no floating point.
 * The hub has already turned the axes to Android's frame, which is Apple's (x right, y up, z out of the screen). Units become Apple's:
 * g (sign reversed: Apple reports gravity, z = -1 lying face up), rad/s, microtesla. */
#ifndef PONG_SENSOR_HID_H
#define PONG_SENSOR_HID_H
#include "PongSsc.h"

/* Every axis is a signed 32-bit field with logical range +-2^23 over a physical range +-P, so the scaling is exact. */
#define PONG_AXES(P_LO, P_HI) \
    0x17, 0x00, 0x00, 0x80, 0xff, 0x27, 0x00, 0x00, 0x80, 0x00, 0x36, (uint8_t)(0x10000 - ((P_HI) << 8 | (P_LO))), \
    (uint8_t)((0x10000 - ((P_HI) << 8 | (P_LO))) >> 8), 0x46, P_LO, P_HI, 0x55, 0x00, 0x75, 0x20, 0x95, 0x03, 0x81, 0x02
#define PONG_MOTION(USAGE, SENSOR, U0, P_LO, P_HI) \
    0x06, 0x00, 0xff, 0x09, USAGE, 0xa1, 0x01, 0x05, 0x20, 0x09, SENSOR, 0xa1, 0x00, \
    0x0a, U0, 0x04, 0x0a, (U0) + 1, 0x04, 0x0a, (U0) + 2, 0x04, PONG_AXES(P_LO, P_HI), 0xc0, 0xc0

/* Two usage pairs per device: the outer {0xff00, n} is what iOS's clients look for, the inner {0x20, n} is what gets a driver. In iOS 27.2.1
 * that is AppleUserHIDEventDriver (DriverKit), which takes 0x11, 0x12, 0x33, 0x73, 0x7a, 0x8a and 0x8b, not the 3D 0x76 and 0x83. */
static const uint8_t pong_hid_accel[] = {PONG_MOTION(0x03, 0x73, 0x53, 0x20, 0x00)};  /* +-32 g */
static const uint8_t pong_hid_gyro[] = {PONG_MOTION(0x09, 0x7a, 0x57, 0x40, 0x00)};   /* +-64 rad/s */
static const uint8_t pong_hid_mag[] = {PONG_MOTION(0x0a, 0x8b, 0x85, 0x00, 0x20)};    /* +-8192 uT */
static const uint8_t pong_hid_proximity[] = {
    0x06, 0x00, 0xff, 0x09, 0x08, 0xa1, 0x01, 0x05, 0x20, 0x09, 0x12, 0xa1, 0x00,
    0x05, 0x0c, 0x0a, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x75, 0x07, 0x95, 0x01, 0x81, 0x03, 0xc0, 0xc0};

/* The orientation service locationd opens for auto-rotate (iOS 27.2.1): sensor page 0x20, usage 0x8a. The event driver turns a bit of
 * page 0xff0c, usages 0x65 (portrait) to 0x6a (face down), that goes from 0 to 1 into the event, and an element inside a {0xff00, 0x23}
 * collection into its child: {0xff15, 2}, 8 bytes, the time, which locationd wants newer each time. The six bits are there twice, so that
 * the same orientation can be said again without a report that clears them. */
enum { PongOrientation = PongSensorCount, PongOrientationBytes = 10 };
static const uint8_t pong_hid_orientation[] = {
    0x05, 0x20, 0x09, 0x8a, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x06,
    0x06, 0x0c, 0xff, 0x19, 0x65, 0x29, 0x6a, 0x81, 0x02, 0x19, 0x65, 0x29, 0x6a, 0x81, 0x02, 0x95, 0x04, 0x81, 0x03,
    0x06, 0x00, 0xff, 0x09, 0x23, 0xa1, 0x00, 0x06, 0x15, 0xff, 0x09, 0x02, 0x75, 0x40, 0x95, 0x01, 0x81, 0x02, 0xc0, 0xc0};

/* NULL: no HID form. iOS's event driver has no ambient light parser, so light stays in the kernel. */
static inline const uint8_t *pong_hid_descriptor(unsigned sensor, uint32_t *bytes) {
    switch (sensor) {
    case PongAccel: *bytes = sizeof pong_hid_accel; return pong_hid_accel;
    case PongGyro: *bytes = sizeof pong_hid_gyro; return pong_hid_gyro;
    case PongMag: *bytes = sizeof pong_hid_mag; return pong_hid_mag;
    case PongProximity: *bytes = sizeof pong_hid_proximity; return pong_hid_proximity;
    case PongOrientation: *bytes = sizeof pong_hid_orientation; return pong_hid_orientation;
    default: *bytes = 0; return NULL;
    }
}
/* A finite float's bits times 2^fraction, rounded to nearest, clamped to +-2^40. */
static inline int64_t pong_float_fixed(uint32_t bits, int fraction) {
    const int exponent = (int)(bits >> 23 & 0xff);
    const uint64_t mantissa = (bits & 0x7fffff) | (exponent ? 0x800000 : 0);
    const int shift = (exponent ? exponent : 1) - 150 + fraction;
    const uint64_t limit = UINT64_C(1) << 40;
    uint64_t v;
    if (shift >= 17) v = mantissa ? limit : 0;
    else if (shift >= 0) v = mantissa << shift;
    else if (shift < -25) v = 0;
    else v = (mantissa + (UINT64_C(1) << (-shift - 1))) >> -shift;
    if (v > limit) v = limit;
    return bits >> 31 ? -(int64_t)v : (int64_t)v;
}
/* Writes the report (no report ID); returns its length, 0 when the sensor has no HID form. */
static inline uint32_t pong_hid_report(unsigned sensor, const uint32_t value[3], uint8_t out[12]) {
    if (sensor == PongProximity) { out[0] = value[0] ? 1 : 0; return 1; }
    if (sensor > PongMag) return 0;
    for (unsigned i = 0; i < 3; ++i) {
        int64_t v;
        if (sensor == PongAccel) {  /* m/s2 -> -g * 2^18; 9.80665 m/s2 = 1 g */
            const int64_t n = pong_float_fixed(value[i], 18) * 100000;
            v = -((n + (n < 0 ? -490332 : 490332)) / 980665);
        } else v = pong_float_fixed(value[i], sensor == PongGyro ? 17 : 10);
        const int64_t limit = 1 << 23;
        v = v > limit ? limit : v < -limit ? -limit : v;
        pong_put32(out + 4 * i, (uint32_t)(int32_t)v);
    }
    return 12;
}
/* UIDeviceOrientation (1 portrait, 2 upside down, 3 left, 4 right, 5 face up, 6 face down) from an accelerometer report, or held when the
 * phone is being moved or is near a diagonal. The idea and the event's numbers are from hackios-xnu-kernel's hid_orientation.h. */
static inline unsigned pong_orientation(const uint8_t report[12], unsigned held) {
    int64_t g[3], sum = 0;
    for (unsigned i = 0; i < 3; ++i) { g[i] = (int32_t)pong_le32(report + 4 * i) / 256; sum += g[i] * g[i]; }  /* 1024 = 1 g */
    const int64_t x = g[0] < 0 ? -g[0] : g[0], y = g[1] < 0 ? -g[1] : g[1], edge = x > y ? x : y;
    if (sum < 768 * 768 || sum > 1280 * 1280) return held;
    if (edge < (held >= 5 ? 640 : 512)) return g[2] < 0 ? 5 : 6;
    if (x - y < 200 && y - x < 200) return held;
    return x > y ? (g[0] < 0 ? 3 : 4) : (g[1] < 0 ? 1 : 2);
}
static inline void pong_orientation_report(unsigned orientation, unsigned turn, uint64_t time, uint8_t out[PongOrientationBytes]) {
    const unsigned bits = 1u << (orientation - 1 + (turn & 1) * 6);
    out[0] = (uint8_t)bits; out[1] = (uint8_t)(bits >> 8);
    for (unsigned i = 0; i < 8; ++i) out[2 + i] = (uint8_t)(time >> (8 * i));
}
#endif
