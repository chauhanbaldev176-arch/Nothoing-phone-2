#!/usr/bin/env python3
"""The video chip's driver (drivers/PongVideo) against pong's own device tree and the pack's rules."""
import re
from pathlib import Path
D = Path(__file__).resolve().parents[1]
video = (D / 'drivers/PongVideo/PongVideo27.cpp').read_text()
memory = (D / 'configs/pong-memory-sm8475.json').read_text()
power = (D / 'configs/pong-power-sm8475.json').read_text()
assert 'kCarveout = 0x9fd00000, kCarveoutSize = 0x700000' in video and '"0x9fd00000"' in memory
assert '0x85700000' in power and 'kCarveout = 0x85700000' not in video          # that is the running audio DSP on pong
assert 'kSids[2] = {0x2180, 0x2187}' in video and 'kSidMasks[2] = {0x400, 0x400}' in video
assert 'v.core.vpu2 = true' in video
start = video[video.index('void pong_video_start(void)'):]
assert start.index('pong_fwpack_find(') < start.index('if (start())')            # never offered to iOS without its firmware
assert video.index('diting_scm_call_lock()') < video.index('smc #0') < video.index('diting_scm_call_unlock()')
assert 'qcom_rpmh_active_request' not in video                                   # votes only through the shared controller
names = re.findall(r'#define (\w+) Iris\1', (D / 'drivers/PongVideo/PongVideoSmmu.h').read_text())
kit = (D / 'drivers/PongVideo/smmu4k/ArmSmmu4KLive.c').read_text()
assert len(names) >= 20 and all(n in names for n in re.findall(r'^ArmSmmu4KStatus (ArmSmmu4K\w+)\(', kit, re.M))
print('OK')
