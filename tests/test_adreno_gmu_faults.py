#!/usr/bin/env python3
"""Host check of the GMU fatal-interrupt test. Run: python3 tests/test_adreno_gmu_faults.py"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/DitingAdreno'

with tempfile.TemporaryDirectory() as tmp:
    # The build generates this header from CpProfile.h; only the values matter here.
    regs = re.findall(r'^#define GEN7_\w+ 0x\w+u$', (DRIVER / 'DitingAdrenoCpProfile.h').read_text(), re.M)
    (Path(tmp) / 'DitingAdrenoRegisters.h').write_text('\n'.join(regs) + '\n')
    # Gmu.c refuses other targets; it has no AArch64 code itself, so the define is enough on a little-endian host.
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-U__aarch64__', '-D__aarch64__=1', '-I', tmp, '-I', DRIVER,
                    ROOT / 'tests/adreno_gmu_faults.c', DRIVER / 'DitingAdrenoPower.c', DRIVER / 'AdrenoFirmware.c',
                    '-o', Path(tmp) / 'check'], check=True)
    subprocess.run([Path(tmp) / 'check'], check=True)
