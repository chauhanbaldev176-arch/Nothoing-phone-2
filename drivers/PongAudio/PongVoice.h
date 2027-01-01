/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The sound of a call: the modem and the audio DSP exchange the speech directly, the CPU only opens the two graphs.
 * voice.cal of the firmware pack (tools/fwpack/voicepack.py, from the phone's own ACDB) and the parameters set beside it.
 * Order and parameters follow UniXNU_marble's package/audio/MarbleVoiceGraph.h and MarbleVoiceEndpoints.h (5b99cfb,
 * Copyright (c) 2026, UniXNU contributors, BSD-2-Clause-Patent). No XNU dependency. */
#ifndef PONG_VOICE_H
#define PONG_VOICE_H
#include <stdint.h>
#include <string.h>

enum { PongVoiceRxOpen, PongVoiceTxOpen, PongVoiceDevices, PongVoiceRxGraph, PongVoiceTxGraph, PongVoiceCal, PongVoiceCals = 5,
       PongVoiceBlobs = PongVoiceCal + PongVoiceCals, PongVoiceMaxBytes = 0x40000 };
#define PONG_VOICE_OP_REGISTER 0x01001008u
#define PONG_VOICE_OP_DEREGISTER 0x01001009u
#define PONG_VOICE_VSID1 0x11c05000u
#define PONG_VOICE_VSID2 0x11dc5000u
#define PONG_VOICE_GAIN_IID 0x41dau      /* the last module of the downlink that can change the level */
#define PONG_VOICE_PID_GAIN 0x08001006u  /* Q13 */
#define PONG_VOICE_PID_ENABLE 0x08001026u
#define PONG_VOICE_GAIN 0x2000u          /* earpiece: 0 dB, the vendor's own level */
#define PONG_VOICE_GAIN_LOUD 0x5a2bu     /* loudspeaker: +9 dB;  the handset path is quiet */

typedef struct { uint32_t offset, bytes; } PongVoiceBlob;
/* 1 when every blob lies in the file, in order, aligned as the DSP needs it. */
static inline int pong_voice_blobs(const uint8_t *p, size_t size, PongVoiceBlob out[PongVoiceBlobs])
{
    uint32_t head[2], next = 16 + sizeof(PongVoiceBlob) * PongVoiceBlobs;
    if (size < next || size > PongVoiceMaxBytes || memcmp(p, "PVOICE01", 8)) return 0;
    memcpy(head, p + 8, sizeof head);
    if (head[0] != PongVoiceBlobs || head[1] != size) return 0;
    memcpy(out, p + 16, sizeof(PongVoiceBlob) * PongVoiceBlobs);
    for (unsigned i = 0; i < PongVoiceBlobs; ++i) {
        const PongVoiceBlob b = out[i];
        if ((b.offset & 63) || b.offset < next || b.offset > size || !b.bytes || (b.bytes & 7) || b.bytes > size - b.offset) return 0;
        next = b.offset + b.bytes;
    }
    return 1;
}
/* Parameters in the command itself: {iid, pid, bytes, 0, data}..., behind the 16-byte command header. Returns the words. */
enum { PongVoiceWords = 40 };
static inline unsigned pong_voice_words(uint32_t out[PongVoiceWords], const uint32_t *params, unsigned words)
{
    if (words > PongVoiceWords - 4) return 0;
    out[0] = out[1] = out[2] = 0; out[3] = 4 * words;
    memcpy(out + 4, params, 4 * words);
    return 4 + words;
}
static inline unsigned pong_voice_vsid(uint32_t out[PongVoiceWords], uint32_t vsid)
{
    const uint32_t p[] = {4, 0x080011bc, 4, 0, vsid, 0};
    return pong_voice_words(out, p, sizeof p / 4);
}
/* What the ACDB leaves to the audio HAL: codec DMA TX3 channel 0, one microphone, 48 kHz on both sides of the voice path. */
static inline unsigned pong_voice_route(uint32_t out[PongVoiceWords], uint32_t vsid)
{
    const uint32_t p[] = {0x43af, 0x08001063, 16, 0, 1, 4, 1, 0,
                          4, 0x08001310, 8, 0, vsid, 1,
                          0x41dd, 0x08001024, 12, 0, 48000, 2u << 16 | 32, 2u << 16 | 1, 0,
                          0x465b, 0x08001024, 12, 0, 48000, 2u << 16 | 32, 2u << 16 | 1, 0};
    return pong_voice_words(out, p, sizeof p / 4);
}
/* shortcut: always the vendor's loudest step (0 of 0..6), the gain limits it; connect iOS's call volume when calls work. */
static inline unsigned pong_voice_keys(uint32_t out[PongVoiceWords], uint32_t vsid)
{
    const uint32_t p[] = {4, 0x0800116b, 32, 0, vsid, 3, 0x08001166, 0, 0x080011b6, 0, 0x08001167, 0};
    return pong_voice_words(out, p, sizeof p / 4);
}
static inline unsigned pong_voice_limit(uint32_t out[PongVoiceWords], uint32_t gain)
{
    const uint32_t p[] = {PONG_VOICE_GAIN_IID, PONG_VOICE_PID_GAIN, 4, 0, gain, 0,
                          PONG_VOICE_GAIN_IID, PONG_VOICE_PID_ENABLE, 4, 0, 1, 0};
    return pong_voice_words(out, p, sizeof p / 4);
}
static inline unsigned pong_voice_read(uint32_t out[PongVoiceWords], uint32_t pid)
{
    const uint32_t p[] = {PONG_VOICE_GAIN_IID, pid, 4, 0, 0, 0};
    return pong_voice_words(out, p, sizeof p / 4);
}
/* The DSP's answers to both reads: is the downlink held at the limit or below it? */
static inline int pong_voice_limited(uint32_t enable, uint32_t gain, uint32_t limit) { return enable == 1 && (gain & 0xffff) <= limit; }
#endif
