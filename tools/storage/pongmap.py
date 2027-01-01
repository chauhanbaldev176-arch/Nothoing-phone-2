#!/usr/bin/env python3
"""Turns `pongpin map` output of iOS's files into the storage map of drivers/NativeUfs/PongExtents.h.

usage: pongmap.py --first LBA --last LBA --id HEX32 --os F --systemos F --data F --stamp F OUTPUT
"""
import argparse
import struct
from pathlib import Path

MAX_EXTENTS = 1024


def pieces(text, name):
    """(bytes, [(physical block, blocks)]) of one file; refuses anything pongpin did not finish or f2fs may move."""
    lines = text.replace('\r', '').split('\n')
    if len(lines) < 4 or not lines[0].startswith('bytes ') or lines[1] != 'pinned 1' or lines[-2:] != ['end', '']:
        raise ValueError(f'{name}: not a complete map of a pinned file')
    size, at, found = int(lines[0].split()[1]), 0, []
    for line in lines[2:-2]:
        logical, physical, blocks = map(int, line.split())
        if logical != at or physical <= 0 or blocks <= 0:
            raise ValueError(f'{name}: hole or bad piece at block {at}')
        if found and found[-1][0] + found[-1][1] == physical:
            found[-1] = (found[-1][0], found[-1][1] + blocks)
        else:
            found.append((physical, blocks))
        at += blocks
    if at * 4096 != size:
        raise ValueError(f'{name}: {at} blocks for {size} bytes')
    return size, found


def storage_map(first, last, ident, windows, stamp):
    """windows: pieces() of OS, SystemOS, Data. f2fs block N is block N of userdata, so LBA first + N."""
    if len(ident) != 16 or len(windows) != 3 or stamp[0] != 4096:
        raise ValueError('needs a 16-byte id, three windows and a one-block stamp')
    extents = [(number, first + physical, blocks) for number, (_, found) in enumerate(windows) for physical, blocks in found]
    if len(extents) > MAX_EXTENTS:
        raise ValueError(f'{len(extents)} pieces, at most {MAX_EXTENTS}')
    used = sorted([(lba, blocks) for _, lba, blocks in extents] + [(first + stamp[1][0][0], 1)])
    if used[0][0] <= first or used[-1][0] + used[-1][1] - 1 > last or any(a + n > b for (a, n), (b, _) in zip(used, used[1:])):
        raise ValueError('a piece is outside userdata or shares blocks with another')
    return (b'PONGMAP1' + ident + struct.pack('<QQQII', first, last, first + stamp[1][0][0], len(extents), 0) +
            b''.join(struct.pack('<IIQQ', number, 0, lba, blocks) for number, lba, blocks in extents))


def stamp_block(ident):
    return (b'PONGSTMP' + ident).ljust(4096, b'\0')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--first', type=int, required=True)
    parser.add_argument('--last', type=int, required=True)
    parser.add_argument('--id', type=bytes.fromhex, required=True)
    for name in ('os', 'systemos', 'data', 'stamp'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('output', type=Path)
    a = parser.parse_args()
    read = {n: pieces(getattr(a, n).read_text(), n) for n in ('os', 'systemos', 'data', 'stamp')}
    a.output.write_bytes(storage_map(a.first, a.last, a.id, [read['os'], read['systemos'], read['data']], read['stamp']))
    print({n: (size, len(found)) for n, (size, found) in read.items()})
