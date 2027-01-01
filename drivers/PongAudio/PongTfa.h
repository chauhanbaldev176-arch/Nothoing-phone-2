/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The amplifier container (tfa98xx.cnt) of the phone's own firmware, and the level limit. No XNU dependency.
 * The container's layout is the one UniXNU-diting's scripts/prepare-diting-audio.py reads. No offset in it is trusted. */
#ifndef PONG_TFA_H
#define PONG_TFA_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum { PongTfaMaxFields = 48, PongTfaBoost = 0x0040 };
typedef struct { uint16_t field, value; } PongTfaField;  /* field: register << 8 | first bit << 4 | bits - 1 */

/* The vendor's temperature and excursion limits run on the audio DSP (libtfadsp_rx), which is not loaded here. Instead: a fixed
 * ceiling (-0.5 dB since 2026-12-27), the bass a phone's speaker cannot play taken out (it is what moves the cone too far), and the boost
 * converter off. The supply is then the battery (4.5 V at most) and a full-scale sample stays below it. Below the ceiling everything is
 * 14 dB louder (2026-12-27, the user found +9 dB with -3 dB still too quiet): a limiter turns the gain down at once for a loud sample and
 * back up over 0.2 s, so that music, whose peaks are full scale already, gets louder too. Any quicker (10 ms until 2027-01-01) and the
 * gain follows the wave itself: 4-7 % distortion on loud sound, now below 1 %, for 0.6 dB less. */
enum { PongAudioLimitDb = 0, PongAudioLimitQ13 = 0x1e35, PongAudioLoudQ13 = 0xa066 };  /* 0x2000 is 0 dB */
static inline void pong_audio_loud_scaled(uint32_t *peak, int32_t frame[2], unsigned vol_q16)
{
    if (!vol_q16) { frame[0] = frame[1] = 0; *peak = 0; return; }
    if (vol_q16 > 65536u) vol_q16 = 65536u;
    const int64_t ceiling = (int64_t)INT32_MAX * PongAudioLimitQ13 / 0x2000 * (int64_t)vol_q16 / 65536ll;
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t size = frame[i] < 0 ? 0u - (uint32_t)frame[i] : (uint32_t)frame[i];
        if (size > *peak) *peak = size;
    }
    int64_t gain = PongAudioLoudQ13;
    if (*peak && *peak * gain > ceiling * 0x2000) gain = ceiling * 0x2000 / *peak;
    for (unsigned i = 0; i < 2; ++i) frame[i] = (int32_t)(frame[i] * gain / 0x2000);
    *peak -= *peak >> 13;
}
static inline void pong_audio_loud(uint32_t *peak, int32_t frame[2])
{
    pong_audio_loud_scaled(peak, frame, 65536u);
}
/* Second-order Butterworth high-pass, 200 Hz at 48 kHz, one channel. Samples go through as Q27, the coefficients are Q28. */
typedef struct { int64_t x1, x2, y1, y2; } PongAudioBass;
static inline int32_t pong_audio_no_bass(PongAudioBass *s, int32_t sample)
{
    const int64_t x = sample / 16;
    int64_t y = (263511885ll * (x - 2 * s->x1 + s->x2) + 526933455ll * s->y1 - 258678628ll * s->y2) / (1 << 28);
    s->x2 = s->x1; s->x1 = x; s->y2 = s->y1; s->y1 = y;
    y *= 16;
    return y > INT32_MAX ? INT32_MAX : y < INT32_MIN ? INT32_MIN : (int32_t)y;
}

typedef struct { const uint8_t *p; uint32_t n; } PongTfaFile;
static inline uint32_t pong_tfa_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
/* A descriptor: 24 bits of offset, 8 bits of kind. At least `need` bytes are at the offset. */
static inline int pong_tfa_ref(const PongTfaFile *f, uint32_t at, uint32_t need, uint32_t *offset, uint8_t *kind)
{
    if (at > f->n || f->n - at < 4) return 0;
    const uint32_t v = pong_tfa_u32(f->p + at);
    *offset = v & 0xffffff; *kind = (uint8_t)(v >> 24);
    return *offset <= f->n && f->n - *offset >= need;
}
static inline int pong_tfa_add(const PongTfaFile *f, uint32_t at, PongTfaField *out, unsigned *count)
{
    const uint32_t v = pong_tfa_u32(f->p + at), value = v & 0xffff, field = v >> 16, width = (field & 15) + 1;
    if (width + ((field >> 4) & 15) > 16 || value >> width || *count == PongTfaMaxFields) return 0;
    out[*count].field = (uint16_t)field; out[*count].value = (uint16_t)value; ++*count;
    return 1;
}
/* The settings for the amplifier at this I2C address: the device's own, then the named profile's entry values. Returns their number, 0 when
 * the container is not understood completely. */
static inline unsigned pong_tfa_profile(const uint8_t *cnt, size_t size, uint8_t address, const char *name, PongTfaField *out)
{
    enum { Profile = 1, Text = 5, Field = 16, Defaults = 17 };
    const PongTfaFile f = {cnt, (uint32_t)size};
    const uint32_t name_bytes = (uint32_t)strlen(name) + 1;
    unsigned count = 0, found = 0;
    if (size < 54 || size > 0xffffff || memcmp(cnt, "PM", 2) || pong_tfa_u32(cnt + 6) != size) return 0;
    const unsigned devices = cnt[40] | cnt[41] << 8;
    for (unsigned d = 0; d < devices && d < 4; ++d) {
        uint32_t dev, profile = 0, o; uint8_t kind;
        if (!pong_tfa_ref(&f, 46 + 4 * d, 12, &dev, &kind) || kind) return 0;
        if (cnt[dev + 2] != address) continue;
        if (found++) return 0;
        for (unsigned k = 0; k < cnt[dev]; ++k) {
            if (!pong_tfa_ref(&f, dev + 12 + 4 * k, 4, &o, &kind)) return 0;
            if (kind == Field && !pong_tfa_add(&f, o, out, &count)) return 0;
            if (kind == Profile) {
                uint32_t text; uint8_t text_kind;
                if (f.n - o < 8 || !pong_tfa_ref(&f, o + 4, 1, &text, &text_kind)) return 0;
                if (f.n - text >= name_bytes && !memcmp(cnt + text, name, name_bytes)) {
                    if (profile) return 0;
                    profile = o;
                }
            }
        }
        if (!profile || !cnt[profile]) return 0;
        for (unsigned k = 0; k + 1 < cnt[profile]; ++k) {
            if (!pong_tfa_ref(&f, profile + 8 + 4 * k, 4, &o, &kind)) return 0;
            if (kind == Defaults) break;  /* what follows are the values for leaving the profile */
            if (kind == Field) { if (!pong_tfa_add(&f, o, out, &count)) return 0; }
            else if (kind != Profile && kind != Text) return 0;
        }
    }
    return found == 1 ? count : 0;
}
#endif
