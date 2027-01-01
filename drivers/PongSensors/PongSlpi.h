/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The sensor DSP's link: DitingAdsp.h's interface under other names (see PongSlpi.cpp). */
#ifndef PONG_SLPI_H
#define PONG_SLPI_H
#define sheng_adsp_channel pong_slpi_channel
#define sheng_adsp_send pong_slpi_send
extern "C" unsigned pong_sensors_mode(void);
#define sheng_adsp_probe pong_slpi_probe
#define ShengAdspChannel PongSlpiChannel
#define native_adsp_stats pong_slpi_stats
#define native_adsp_text pong_slpi_text
#include "../DitingPower/DitingAdsp.h"
#ifdef __cplusplus
extern "C" {
#endif
void sheng_adsp_probe(void);
extern volatile int32_t native_adsp_stats[16];
extern char native_adsp_text[96];
#ifdef __cplusplus
}
#endif
#endif
