/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PongVoice.h: a damaged voice.cal is refused, the parameters are well formed, and only the limit or less counts as limited.
 * Argument: the phone's real voice.cal. */
#include "../drivers/PongAudio/PongVoice.h"
#include "../drivers/PongAudio/PongTfa.h"
#include "../drivers/DitingPower/DitingAudioReach.h"
#include "../drivers/DitingPower/DitingGpr.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void framed(const uint32_t *w, unsigned n)
{
    unsigned at = 4;
    assert(n && w[3] == 4 * (n - 4));
    while (at < n) {assert(at + 4 <= n && w[at + 3] == 0); at += 4 + (w[at + 2] + 7) / 8 * 2;}
    assert(at == n);
}
int main(int argc, char **argv)
{
    static uint8_t file[PongVoiceMaxBytes + 1];
    PongVoiceBlob b[PongVoiceBlobs];
    size_t size = 128 + 64 * PongVoiceBlobs;
    uint32_t head[2] = {PongVoiceBlobs, (uint32_t)size};
    memcpy(file, "PVOICE01", 8); memcpy(file + 8, head, 8);
    for (unsigned i = 0; i < PongVoiceBlobs; ++i) {b[i].offset = 128 + 64 * i; b[i].bytes = 64;}
    memcpy(file + 16, b, sizeof b);
    if (argc > 1) {FILE *f = fopen(argv[1], "rb"); assert(f); size = fread(file, 1, sizeof file, f); fclose(f);}
    assert(pong_voice_blobs(file, size, b));
    assert(!pong_voice_blobs(file, size - 1, b) && !pong_voice_blobs(file, 20, b));
    for (unsigned at = 0; at < 16 + sizeof b; ++at) {   /* any single high bit in the header is noticed */
        file[at] ^= 0x80;
        if (at < 16 || (at & 3) == 3 || !(at & 3)) assert(!pong_voice_blobs(file, size, b) || (at >= 16 && b[(at - 16) / 8].bytes));
        for (unsigned i = 0; pong_voice_blobs(file, size, b) && i < PongVoiceBlobs; ++i) assert(b[i].offset + (uint64_t)b[i].bytes <= size);
        file[at] ^= 0x80;
    }
    uint32_t w[PongVoiceWords];
    framed(w, pong_voice_vsid(w, PONG_VOICE_VSID1)); framed(w, pong_voice_route(w, PONG_VOICE_VSID2));
    framed(w, pong_voice_keys(w, PONG_VOICE_VSID1)); framed(w, pong_voice_limit(w, PONG_VOICE_GAIN_LOUD)); framed(w, pong_voice_read(w, PONG_VOICE_PID_GAIN));
    const uint32_t g = PONG_VOICE_GAIN;
    assert(g == 0x2000 && PONG_VOICE_GAIN_LOUD > g && pong_voice_limited(1, g, g) && pong_voice_limited(1, 0, g) && !pong_voice_limited(0, g, g) &&
           !pong_voice_limited(1, g + 1, g) && !pong_voice_limited(1, PONG_VOICE_GAIN_LOUD, g));
    /* the DSP's answer to a read must reach the waiting caller: DitingAudio.cpp next() drops everything that parses to 0 or less */
    const uint32_t told[] = {0, PONG_VOICE_GAIN_IID, PONG_VOICE_PID_GAIN, 4, 0, PONG_VOICE_GAIN, 0}, refused[] = {2};
    uint8_t wire[128]; ArAnswer a; GprPacket p = {0};
    p.dst_domain = GPR_DOMAIN_APPS; p.src_domain = GPR_DOMAIN_ADSP; p.src_port = AR_APM_IID; p.dst_port = 1; p.token = 7; p.opcode = AR_OP_GET_CFG_DONE;
    assert(ar_parse(wire, gpr_encode(wire, sizeof wire, &p, told, sizeof told), &a) > 0);
    assert(a.token == 7 && a.status == 0 && a.handle == PONG_VOICE_GAIN_IID && a.parameter == PONG_VOICE_PID_GAIN && a.value == PONG_VOICE_GAIN);
    assert(ar_parse(wire, gpr_encode(wire, sizeof wire, &p, refused, sizeof refused), &a) > 0 && a.status == 2);
    puts("OK");
    return 0;
}
