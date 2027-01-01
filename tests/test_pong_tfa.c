/* The container parser and the level limit. Arguments: a real tfa98xx.cnt, when there is one. */
#include "../drivers/PongAudio/PongTfa.h"
#include <math.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t b[256];
static unsigned end;
static void ref(unsigned at, unsigned offset, unsigned kind) { const uint32_t v = offset | kind << 24; memcpy(b + at, &v, 4); }
static unsigned field(unsigned id, unsigned value) { const uint32_t v = value | id << 16; memcpy(b + end, &v, 4); end += 4; return end - 4; }
/* One device at 0x34: a field, and the profile "speaker" with one entry value and one exit value. */
static void build(unsigned kind) {
    memset(b, 0, sizeof b); memcpy(b, "PM", 2); b[6] = sizeof b - 1; b[40] = 1;
    ref(46, 60, 0); b[60] = 2; b[62] = 0x34; end = 120;
    memcpy(b + 200, "speaker", 8);
    ref(72, field(0x20c3, 2), 16); ref(76, 90, 1);
    b[90] = 4; ref(94, 200, 3); ref(98, field(0x0040, 1), kind); ref(102, 0, 17); ref(106, field(0x0255, 9), 16);
}
int main(int argc, char **argv) {
    PongTfaField f[PongTfaMaxFields];
    build(16);
    const size_t n = sizeof b - 1;
    assert(pong_tfa_profile(b, n, 0x34, "speaker", f) == 2 && f[0].field == 0x20c3 && f[0].value == 2 && f[1].field == PongTfaBoost && f[1].value == 1);
    assert(!pong_tfa_profile(b, n, 0x35, "speaker", f) && !pong_tfa_profile(b, n, 0x34, "receiver", f) && !pong_tfa_profile(b, n - 1, 0x34, "speaker", f));
    build(4); assert(!pong_tfa_profile(b, n, 0x34, "speaker", f));  /* a DSP message instead of a register */
    srand(1);
    for (int i = 0; i < 200000; ++i) {  /* damaged files: no read outside (run with the address sanitizer) */
        build(16);
        for (int j = rand() % 6; j >= 0; --j) b[40 + rand() % 170] = (uint8_t)rand();
        uint8_t *exact = malloc(n); memcpy(exact, b, n);
        assert(pong_tfa_profile(exact, n, 0x34, "speaker", f) <= PongTfaMaxFields); free(exact);
    }
    /* quiet sound is 14 dB louder, nothing ever passes -0.5 dB, silence stays silent, and after a loud sample the gain comes back */
    { uint32_t peak = 0; int32_t f[2] = {0, 0}, most = 0;
      pong_audio_loud(&peak, f); assert(!f[0] && !f[1]);
      f[0] = 0x200000; f[1] = -0x200000; pong_audio_loud(&peak, f); assert(f[0] == 0xa06600 && f[1] == -0xa06600);
      for (int i = 0; i < 480000; ++i) {
          const int shift = rand() % 24; f[0] = (int32_t)((uint32_t)rand() << 1) >> shift; f[1] = rand() % 9 ? f[0] / 3 : INT32_MIN; pong_audio_loud(&peak, f);
          for (int j = 0; j < 2; ++j) if (abs(f[j]) > most) most = abs(f[j]);
      }
      assert(most <= INT32_MAX * 0.9443 && most > INT32_MAX * 0.94 && PongAudioLimitDb == 0);
      for (int i = 0; i < 48000; ++i) { f[0] = f[1] = 0x200000; pong_audio_loud(&peak, f); }
      assert(f[0] == 0xa06600); }
    /* the bass goes, the rest stays, and the worst signal neither overflows nor rings on */
    for (int hz = 25; hz <= 6400; hz *= 4) {
        PongAudioBass s = {0}; double peak = 0;
        for (int i = 0; i < 48000; ++i) { const double y = pong_audio_no_bass(&s, (int32_t)(1e9 * sin(6.283185307 * hz * i / 48000))); if (i > 24000 && fabs(y) > peak) peak = fabs(y); }
        assert(hz < 100 ? peak < 0.02e9 : hz == 100 ? peak < 0.26e9 : peak > 0.92e9 && peak < 1.01e9);
    }
    { PongAudioBass s = {0}; int32_t y = 0;
      for (int i = 0; i < 480000; ++i) (void)pong_audio_no_bass(&s, rand() & 1 ? INT32_MAX : INT32_MIN);
      for (int i = 0; i < 48000; ++i) y = pong_audio_no_bass(&s, 0);
      assert(y > -100000 && y < 100000); }
    if (argc > 1) {
        static uint8_t real[1 << 16]; FILE *h = fopen(argv[1], "rb"); assert(h);
        const size_t bytes = fread(real, 1, sizeof real, h); fclose(h);
        for (unsigned a = 0x34; a < 0x36; ++a) assert(pong_tfa_profile(real, bytes, (uint8_t)a, "speaker", f) == 34);
        puts("real container OK");
    }
    puts("OK");
}
