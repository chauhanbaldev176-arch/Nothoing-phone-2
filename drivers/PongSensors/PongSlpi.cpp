// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong's sensor DSP (SLPI): the ADSP's PAS boot, SMP2P and GLINK code compiled again with the SLPI's numbers, all from the live FDT
// (remoteproc-slpi@02400000, smp2p-dsps) except the PAS id 12 and the crash item 424, which are Linux's sm8350_slpi_resource.
// The signed image comes only from the RAM firmware pack ("slpi.mbn").
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <libkern/libkern.h>
#include "../DitingPower/PongFwPack.h"
static uint8_t *image;
static size_t imageBytes;
extern "C" {
static int pong_slpi_fw_open(const char *, void **handle, uint64_t *size)
{
    const int rc = pong_fwpack_load("slpi.mbn", &image, &imageBytes);
    if (rc) return rc == ENOENT ? ENODEV : rc;  // ENOENT would be retried for 90 s; the pack does not change
    *handle = &image; *size = imageBytes;
    return 0;
}
static int pong_slpi_fw_read(void *, uint64_t offset, void *to, size_t length)
{
    if (!image || offset > imageBytes || length > imageBytes - offset) return EINVAL;
    memcpy(to, image + offset, length);
    return 0;
}
static void pong_slpi_fw_close(void *)
{
    if (image) IOFreeData(image, imageBytes);
    image = nullptr;
}
}
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-const-variable"
#pragma clang diagnostic ignored "-Wunused-variable"
#define PONG_SLPI_BUILD 1
#define sheng_fw_open pong_slpi_fw_open
#define sheng_fw_read pong_slpi_fw_read
#define sheng_fw_close pong_slpi_fw_close
#include "PongSlpi.h"
#include "../DitingPower/DitingAdsp.cpp"
