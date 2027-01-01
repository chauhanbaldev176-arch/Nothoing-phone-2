/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_HAPTIC_H
#define PONG_HAPTIC_H
#ifdef __cplusplus
extern "C" {
#endif
/* ms 0: a click; otherwise a buzz, at most 1000 ms. strength 1..255 of the safe limit; 0 stops. */
bool pong_haptic_play(unsigned ms, unsigned strength);
unsigned pong_haptic_usb_command(const char *line, char *out, unsigned cap);
void pong_haptic27_start(void);
#ifdef __cplusplus
}
#endif
#endif
