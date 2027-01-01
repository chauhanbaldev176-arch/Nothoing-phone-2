#!/usr/bin/env python3
"""iOS's empty Data disk: a GPT with one APFS volume, which is what NativeUfs and the kernel's mount expect.

usage: make-data.py OUTPUT [GIB]      (sparse file; 16 GiB by default)
"""
import binascii
import os
import struct
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

APFSPROGS = Path.home() / 'hakios/build/apfsprogs/root/usr/sbin'     # Ubuntu's apfsprogs package, unpacked
DATA_UUID = '24B15600-2721-4D17-9A56-D17124B15601'      # compiled into the kernel (kern_exec.c, data_uuid)
APFS = uuid.UUID('7C3457EF-0000-11AA-AA11-00306543ECAC')
SECTOR, FIRST, TAIL = 512, 40, 40                       # sectors; 40 keeps the partition on a 4 KiB block


def header(at, other, table, entries_crc, disk_id, sectors):
    body = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, at, other, 34, sectors - 34,
                       disk_id.bytes_le, table, 128, 128, entries_crc)
    return (body[:16] + struct.pack('<I', binascii.crc32(body)) + body[20:]).ljust(SECTOR, b'\0')


def check_space_manager(volume):
    """Apple's spaceman_sanity_check (iOS 27) wants the second device's address list behind the first one's, even if empty."""
    with open(volume, 'rb') as f:
        def block(n):
            f.seek(n * 4096)
            return f.read(4096)
        count, _, base = struct.unpack_from('<IIQ', block(0), 104)
        for at in range(base, base + count):
            b = block(at)
            if b[24] != 0x0c:                               # checkpoint map
                continue
            for i in range(struct.unpack_from('<I', b, 36)[0]):
                kind, _, size, _, _, _, where = struct.unpack_from('<IIIIQQQ', b, 40 + 40 * i)
                if kind & 0xffff == 5:                      # space manager
                    s = block(where)
                    lists, groups = struct.unpack_from('<II', s, 64)
                    first, second = struct.unpack_from('<I', s, 80)[0], struct.unpack_from('<I', s, 128)[0]
                    if first + 8 * (groups or lists) <= second <= size:
                        return
    raise SystemExit('iOS would refuse this space manager')


def make(output, size):
    sectors = size // SECTOR
    last = sectors - TAIL - 1
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        volume, blocks = Path(work) / 'volume', (last + 1 - FIRST) * SECTOR // 4096
        with open(volume, 'wb') as f:
            f.truncate(blocks * 4096)
        subprocess.run([APFSPROGS / 'mkapfs', '-s', '-L', 'Data', '-u', DATA_UUID, volume, str(blocks)], check=True)
        subprocess.run([APFSPROGS / 'apfsck', '-cuw', volume], check=True)
        check_space_manager(volume)
        subprocess.run(['dd', f'if={volume}', f'of={output}', 'bs=4096', f'seek={FIRST * SECTOR // 4096}', 'conv=sparse', 'status=none'], check=True)
    entry = APFS.bytes_le + uuid.uuid4().bytes_le + struct.pack('<QQQ', FIRST, last, 0) + 'Data'.encode('utf-16le').ljust(72, b'\0')
    entries, disk_id = entry.ljust(128 * 128, b'\0'), uuid.uuid4()
    crc = binascii.crc32(entries)
    mbr = bytearray(SECTOR)
    struct.pack_into('<B3sB3sII', mbr, 446, 0, b'\0\2\0', 0xee, b'\xff\xff\xff', 1, min(sectors - 1, 0xffffffff))
    mbr[510:] = b'\x55\xaa'
    with open(output, 'r+b') as f:
        f.truncate(size)
        f.write(bytes(mbr) + header(1, sectors - 1, 2, crc, disk_id, sectors) + entries)
        f.seek((sectors - 33) * SECTOR)
        f.write(entries + header(sectors - 1, 1, sectors - 33, crc, disk_id, sectors))


if __name__ == '__main__':
    out, gib = Path(sys.argv[1]).resolve(), int(sys.argv[2]) if len(sys.argv) > 2 else 16
    if out.exists():
        raise SystemExit(f'{out} exists')
    make(out, gib << 30)
    print(out, out.stat().st_size, 'bytes,', os.stat(out).st_blocks * 512, 'on disk')
