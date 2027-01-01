#!/usr/bin/env python3
"""Check pongPkg MemoryMapLib.c against configs/pong-memory-sm8475.json.

Fails when DDR descriptors overlap, leave a live bank, or a live reserved-memory region is
not covered by a non-allocatable descriptor, or when the FD in pong.toml is not "UEFI FD".
"""
import json
import re
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROW = re.compile(r'\{"([^"]+)",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+),\s*(\w+),\s*(\w+),\s*\w+,\s*(\w+),')


def main():
    source = (HERE / 'pongPkg/Library/MemoryMapLib/MemoryMapLib.c').read_text()
    rows = [(n, int(a, 16), int(s, 16), hob, res, typ) for n, a, s, hob, res, typ in ROW.findall(source)]
    memory = json.loads((HERE.parent / 'configs/pong-memory-sm8475.json').read_text())
    banks = []
    for b in sorted(memory['dram'], key=lambda b: int(b['base'], 16)):
        base, size = int(b['base'], 16), int(b['size'], 16)
        if banks and sum(banks[-1]) == base:  # adjacent live banks form one run
            banks[-1] = (banks[-1][0], banks[-1][1] + size)
        else:
            banks.append((base, size))
    ddr = sorted((r for r in rows if r[4] in ('MEM_RES', 'SYS_MEM')), key=lambda r: r[1])
    errors = []
    for (n1, a1, s1, *_), (n2, a2, *_ ) in zip(ddr, ddr[1:]):
        if a1 + s1 > a2:
            errors.append(f'{n1} overlaps {n2}')
    for name, base, size, *_ in ddr:
        if not any(b <= base and base + size <= b + s for b, s in banks):
            errors.append(f'{name} 0x{base:x}+0x{size:x} is outside every live bank')
    held = [(a, s) for _, a, s, _, _, typ in ddr if typ != 'Conv']
    for region in memory['reserved']:
        base, size = int(region['base'], 16), int(region['size'], 16)
        if not any(a <= base and base + size <= a + s for a, s in held):
            errors.append(f'reserved {region["name"]} 0x{base:x}+0x{size:x} is not held by a descriptor')
    fd = tomllib.loads((HERE / 'pong.toml').read_text())['uefi_fd']
    if not any(n == 'UEFI FD' and a == fd['base'] and s == fd['size'] for n, a, s, *_ in rows):
        errors.append('pong.toml [uefi_fd] does not match the "UEFI FD" descriptor')
    dsc = (HERE / 'pongPkg/pong.dsc').read_text()
    stack = [int(re.search(name + r'\|(0x[0-9A-Fa-f]+)', dsc)[1], 16) for name in ('PcdCPUCoresStackBase', 'PcdCPUCorePrimaryStackSize')]
    if not any(n == 'UEFI Stack' and [a, s] == stack for n, a, s, *_ in rows):
        errors.append('pong.dsc stack PCDs do not match the "UEFI Stack" descriptor')
    print(f'{len(rows)} descriptors, {len(memory["reserved"])} live reserved regions checked')
    for error in errors:
        print('ERROR', error)
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
