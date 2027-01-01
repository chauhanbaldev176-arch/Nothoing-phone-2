/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What iOS may ask the modem through the CommCenter bridge. Host-tested (tests/test_pong_modem.c). */
#ifndef PONG_COMMCENTER_GATE_H
#define PONG_COMMCENTER_GATE_H
#include <stdint.h>
enum { PongHostWds = 1, PongHostDms = 2, PongHostWms = 5, PongHostVoice = 9 };
static inline bool pong_host_whole(const uint8_t *p, uint32_t n) {return p && n >= 7 && (uint32_t)(p[5] | p[6] << 8) == n - 7;}
/* The WMS requests that send nothing to anyone: what receiving needs, the acknowledgement (0x37) included. Raw Send (0x20), its variants
 * and every request not known to be harmless are not here. */
static inline bool pong_host_receives(uint32_t message) {
    static const uint8_t known[] = {0x00, 0x01, 0x1e, 0x1f, 0x22, 0x23, 0x24, 0x30, 0x31, 0x32, 0x33, 0x34, 0x36, 0x37, 0x47, 0x48, 0x4a, 0x4c, 0x58, 0x5c};
    for (uint32_t i = 0; i < sizeof known; ++i) if (known[i] == message) return true;
    return false;
}
/* Refused: every call and USSD request without `voice`; SMS altogether with `sms` 0, and sending with 1, because iOS's own activation SMS
 * cannot be told from the owner's for certain; and always the start of a data session, because the one of en1 has the multiplexer id that
 * iOS would use. Whatever is not a whole message is refused too. */
static inline bool pong_host_refused(uint32_t service, const uint8_t *p, uint32_t n, bool voice, unsigned sms) {
    if (!pong_host_whole(p, n)) return true;
    if (service == PongHostVoice) return !voice;
    if (service == PongHostWms) return sms != 2 && !(sms == 1 && pong_host_receives(p[3] | (uint32_t)p[4] << 8));
    return service == PongHostWds && p[3] == 0x20 && !p[4];
}
/* The operating mode iOS sets (0 online), or -1: another message. */
static inline int pong_host_mode(uint32_t service, const uint8_t *p, uint32_t n) {
    return service == PongHostDms && pong_host_whole(p, n) && n == 11 && !p[0] && p[3] == 0x2e && !p[4] && p[7] == 1 && p[8] == 1 && !p[9] ? p[10] : -1;
}
/* The failed answer to a request: QMI error 94, not supported. */
static inline uint32_t pong_host_refusal(const uint8_t *p, uint8_t out[14]) {
    const uint8_t answer[14] = {2, p[1], p[2], p[3], p[4], 7, 0, 2, 4, 0, 1, 0, 94, 0};
    __builtin_memcpy(out, answer, sizeof answer);
    return sizeof answer;
}
#endif
