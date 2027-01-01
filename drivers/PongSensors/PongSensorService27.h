/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real in-kernel IOHIDEventService subclasses for pong (SM8475, iOS 27.2.1 / 24B156):
 *   PongAccelService     (0xFF00 / 0x0003)
 *   PongGyroService      (0xFF00 / 0x0009)
 *   PongCompassService   (0xFF00 / 0x000A)
 *   PongAlsService       (0xFF00 / 0x0004)
 *   PongProximityService (0xFF00 / 0x0008)
 *   PongTemperatureService (0xFF00 / 0x0005), twice
 *
 * Architecture adapted from Thxsry-unixnu-elden/drivers/sensors/EldenSensorService.{h,cpp} (24B156-verified, 0 crashes)
 * and NamiOS/xnu/src/iokit/Kernel/arm/hid/SweetHID.cpp (ALS Placement=1 / color props, Prox DisplayIntegrated).
 * Zero floating-point instructions (pure 64-bit integer Q16.16 math). */
#ifndef PONG_SENSOR_SERVICE27_H
#define PONG_SENSOR_SERVICE27_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
class IOService;
extern "C" {
#else
struct IOService;
#endif

#define PONG_HID_PAGE_APPLE_VENDOR       0xFF00u
#define PONG_HID_USAGE_APPLE_ACCEL       0x0003u
#define PONG_HID_USAGE_APPLE_ALS         0x0004u
#define PONG_HID_USAGE_APPLE_TEMPERATURE 0x0005u
#define PONG_HID_USAGE_APPLE_PROX        0x0008u
#define PONG_HID_USAGE_APPLE_GYRO        0x0009u
#define PONG_HID_USAGE_APPLE_COMPASS     0x000Au

#define PONG_HID_EVENT_TYPE_ALS          12u
#define PONG_HID_EVENT_TYPE_PROXIMITY    14u
#define PONG_HID_EVENT_TYPE_TEMPERATURE  15u

/* Verified 24B156 proximity detectionMask bits (LargeBodyContact | Optical). */
#define PONG_HID_PROX_MASK_LARGE_BODY    0x0040u
#define PONG_HID_PROX_MASK_OPTICAL       0x0400u
#define PONG_HID_PROX_MASK_NEAR          (PONG_HID_PROX_MASK_LARGE_BODY | PONG_HID_PROX_MASK_OPTICAL)

#define PONG_SNS_LOCATION_ACCEL          0x504E4741u /* 'PNGA' */
#define PONG_SNS_LOCATION_GYRO           0x504E4747u /* 'PNGG' */
#define PONG_SNS_LOCATION_ALS            0x504E474Cu /* 'PNGL' */
#define PONG_SNS_LOCATION_MAG            0x504E474Du /* 'PNGM' */
#define PONG_SNS_LOCATION_PROX           0x504E4750u /* 'PNGP' */

/* Pure integer IEEE-754 float32 -> IOFixed 16.16 scale constants:
 *   Accel m/s^2 -> G    : 1 / 9.80665 * 2^30 = 109491193
 *   Gyro  rad/s -> deg/s: 180 / pi    * 2^24 = 961263687
 *   Mag   uT    -> uT   : 1.0         * 2^30 = 1 << 30 */
#define PONG_SNS_SCALE_ACCEL_G_NUM       109491193LL
#define PONG_SNS_SCALE_ACCEL_G_SHIFT     30
#define PONG_SNS_SCALE_GYRO_DEG_NUM      961263687LL
#define PONG_SNS_SCALE_GYRO_DEG_SHIFT    24
#define PONG_SNS_SCALE_MAG_UT_NUM        (1LL << 30)
#define PONG_SNS_SCALE_MAG_UT_SHIFT      30

#define PONG_SNS_AXIS_FLIP_X             (1u << 0)
#define PONG_SNS_AXIS_FLIP_Y             (1u << 1)
#define PONG_SNS_AXIS_FLIP_Z             (1u << 2)
#define PONG_SNS_AXIS_SWAP_XY            (1u << 3)

static inline int32_t pong_sns_neg_i32(int32_t v) {
    return (v == INT32_MIN) ? INT32_MAX : -v;
}

static inline int32_t pong_sns_f32_to_iofixed(uint32_t bits, int64_t scale_num, int scale_shift) {
    uint32_t neg = (bits >> 31) & 1u;
    uint32_t raw_exp = (bits >> 23) & 0xffu;
    uint32_t frac = bits & 0x7fffffu;
    if (raw_exp == 0xffu || raw_exp == 0u) return 0;
    int exp = (int)raw_exp - 127;
    uint64_t sig = (1ULL << 23) | (uint64_t)frac;
    uint64_t prod = sig * (uint64_t)scale_num;
    int sh = exp - 7 - scale_shift;
    uint64_t mag = 0u;
    if (sh >= 0) {
        mag = (sh >= 40 || (prod >> (63 - sh)) != 0u) ? (uint64_t)INT32_MAX : (prod << sh);
    } else {
        int rsh = -sh;
        mag = (rsh >= 63) ? 0u : ((prod + (1ULL << (rsh - 1))) >> rsh);
    }
    if (mag > (uint64_t)INT32_MAX) mag = (uint64_t)INT32_MAX;
    return neg ? -(int32_t)mag : (int32_t)mag;
}

static inline void pong_sns_apply_axis(int32_t v[3], uint32_t mask) {
    if (mask & PONG_SNS_AXIS_SWAP_XY) { int32_t t = v[0]; v[0] = v[1]; v[1] = t; }
    if (mask & PONG_SNS_AXIS_FLIP_X) v[0] = pong_sns_neg_i32(v[0]);
    if (mask & PONG_SNS_AXIS_FLIP_Y) v[1] = pong_sns_neg_i32(v[1]);
    if (mask & PONG_SNS_AXIS_FLIP_Z) v[2] = pong_sns_neg_i32(v[2]);
}

static inline void pong_sns_convert_accel(const uint32_t raw[3], uint32_t mask, int32_t out[3]) {
    for (int i = 0; i < 3; ++i)
        out[i] = pong_sns_neg_i32(pong_sns_f32_to_iofixed(raw[i], PONG_SNS_SCALE_ACCEL_G_NUM, PONG_SNS_SCALE_ACCEL_G_SHIFT));
    pong_sns_apply_axis(out, mask);
}

static inline void pong_sns_convert_gyro_deg(const uint32_t raw[3], uint32_t mask, int32_t out[3]) {
    for (int i = 0; i < 3; ++i)
        out[i] = pong_sns_f32_to_iofixed(raw[i], PONG_SNS_SCALE_GYRO_DEG_NUM, PONG_SNS_SCALE_GYRO_DEG_SHIFT);
    pong_sns_apply_axis(out, mask);
}

static inline void pong_sns_convert_mag_ut(const uint32_t raw[3], uint32_t mask, int32_t out[3]) {
    for (int i = 0; i < 3; ++i)
        out[i] = pong_sns_f32_to_iofixed(raw[i], PONG_SNS_SCALE_MAG_UT_NUM, PONG_SNS_SCALE_MAG_UT_SHIFT);
    pong_sns_apply_axis(out, mask);
}

/* Convert signed Q16.16 integer offset (milli-units, e.g. from SEE mag_cal/gyro_cal) -> Q16.16. */
static inline int32_t pong_sns_milli_to_q16(int32_t milli) {
    return (int32_t)(((int64_t)milli << 16) / 1000LL);
}

/* Hundredths of a degree C -> Q16.16. */
static inline int32_t pong_sns_centi_to_q16(int32_t centi) {
    return (int32_t)(((int64_t)centi << 16) / 100LL);
}

/* Pure integer sphere-fit hard-iron offset update in Q16.16 uT (Earth field ~48.5 uT = 3178496 in Q16.16).
 * Handles pong's initial ~505 uT MMC56x3x offset smoothly with zero FP ops. */
struct PongMagBiasState {
    int32_t filt[3];
    int32_t bias[3];
    int32_t last[3];
    uint32_t seen;
};

static inline uint32_t pong_isqrt64(uint64_t x) {
    uint64_t r = 0, bit = 1ULL << 62;
    while (bit > x) bit >>= 2;
    while (bit != 0) {
        if (x >= r + bit) { x -= r + bit; r = (r >> 1) + bit; }
        else { r >>= 1; }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static inline int32_t pong_abs_i32(int32_t v) { return v < 0 ? -v : v; }

static inline void pong_mag_bias_apply(struct PongMagBiasState *st, int32_t v[3]) {
    if (!st->seen) {
        for (int i = 0; i < 3; ++i) st->filt[i] = st->bias[i] = st->last[i] = v[i];
        st->seen = 1;
        v[0] = v[1] = v[2] = 0;
        return;
    }
    for (int i = 0; i < 3; ++i)
        st->filt[i] = (int32_t)(((int64_t)st->filt[i] * 3 + v[i]) / 4);
    if (st->seen < 5) {
        st->seen++;
        for (int i = 0; i < 3; ++i) { st->bias[i] = st->filt[i]; st->last[i] = st->filt[i]; v[i] = 0; }
        return;
    }
    const int64_t dx = (int64_t)st->filt[0] - st->bias[0];
    const int64_t dy = (int64_t)st->filt[1] - st->bias[1];
    const int64_t dz = (int64_t)st->filt[2] - st->bias[2];
    const uint64_t r2 = (uint64_t)(dx * dx + dy * dy + dz * dz);
    const int32_t r = (int32_t)pong_isqrt64(r2);
    const int32_t l1 = pong_abs_i32(st->filt[0] - st->last[0]) +
                       pong_abs_i32(st->filt[1] - st->last[1]) +
                       pong_abs_i32(st->filt[2] - st->last[2]);
    constexpr int32_t kEarthQ16 = 3178496;  /* 48.5 uT */
    constexpr int32_t kMaxRQ16  = 19660800; /* 300 uT */
    constexpr int32_t kMinL1Q16 = 196608;   /* 3 uT */
    constexpr int32_t kMaxStep  = 163840;   /* 2.5 uT */
    if (l1 >= kMinL1Q16 && r > 65536 && r <= kMaxRQ16) {
        for (int i = 0; i < 3; ++i) st->last[i] = st->filt[i];
        const int64_t err = (int64_t)r - kEarthQ16;
        const int64_t d[3] = {dx, dy, dz};
        for (int i = 0; i < 3; ++i) {
            int64_t step = (err * d[i]) / ((int64_t)r * 20);
            if (step > kMaxStep) step = kMaxStep;
            if (step < -kMaxStep) step = -kMaxStep;
            st->bias[i] += (int32_t)step;
        }
    } else if (r > kMaxRQ16) {
        st->bias[0] += (int32_t)(dx / 4);
        st->bias[1] += (int32_t)(dy / 4);
        st->bias[2] += (int32_t)(dz / 4);
    }
    for (int i = 0; i < 3; ++i) v[i] -= st->bias[i];
}

typedef void (*PongSensorRateCb)(void *ctx, unsigned sensor, uint32_t interval_us);

/* Registers all 6 IOHIDEventService subclasses after IOHIDFamily is loaded. Idempotent. */
bool pong_sensor_service_register(void);
bool pong_sensor_service_start(IOService *provider, PongSensorRateCb cb, void *ctx);
int pong_sensor_service_submit(unsigned sensor, const uint32_t raw_bits[3], uint64_t timestamp,
                               const uint32_t *cal_bias_bits, uint32_t axis_mask);
void pong_sensor_service_counters(unsigned sensor, uint32_t *ok, uint32_t *err, int32_t *last_err);

#ifdef __cplusplus
}
#endif
#endif /* PONG_SENSOR_SERVICE27_H */
