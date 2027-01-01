// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
// xbl_cfg.elf, for Mav23, Mav24 and Mav25 alike. For Mav25 this was 21, which is the first boot loader (libBBUpdater of 24B156, the image
// numbers of its programmer items): the host has pushed that one through BHI already, xbl_sc, sequencer_ram and soc_view in one piece.
static const uint32_t bb_sahara_images[] = { 0x26u };
