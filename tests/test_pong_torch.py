#!/usr/bin/env python3
"""The torch writes only its own module, reads every write back and switches itself off."""
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / 'drivers/NativeHid27/DitingButtons27.cpp').read_text()
torch = src[src.index('constexpr uint32_t kFlashPpid'):src.index('void look(KeyState &k,')]
assert 'kFlashPpid = 0x2eeu' in torch and torch.count('peripheralWrite(') == 1 and 'peripheralWrite(gFlash' in torch
assert 'back == v' in torch and '& 7u) == 0' in torch and 'id[0] == 0x18' in torch   # read back; ours to write; the right chip
code = int(torch.split('kTorchCode = ')[1].split(';')[0])
assert (code + 1) * 12.5 <= 125                                                     # mA a LED: never above another phone's torch
light, run = torch[torch.index('bool torchLight('):torch.index('void torchRun(')], torch[torch.index('void torchRun('):]
assert light.index('0x3e + i') < light.index('0x42 + i') < light.index('0x46, 0x80, 0x80') < light.index('0x4e, 0x0f, gTorchMask')
assert 'kTorchSeconds * NSEC_PER_SEC) gTorchWant = 0' in run and run.count('torchOff()') == 3
print('torch ok')
