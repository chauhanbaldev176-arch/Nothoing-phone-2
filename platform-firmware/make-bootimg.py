#!/usr/bin/env python3
"""Pack the pong UEFI into an Android boot v4 image for `fastboot boot` (RAM only; never flash).

kernel slot = gzip(BootShim.bin + SILICIUM_UEFI.fd) + pong DTB (Resources/Configs/pong.toml:
gzip, append_dtb). ramdisk = --ramdisk (default empty: the template that
scripts/build-pong-ios27-bootimg.py fills with the PONGFAT1 payload). os_version and
os_patch_level stay 0, which ABL needs for an unsigned image.

AOSP mkbootimg.py is run unmodified from its own directory under `python3 -I`; its only
non-stdlib import (gki.generate_gki_certificate, used only for GKI signing) is stubbed.
"""
import argparse
import gzip
import hashlib
import runpy
import struct
import sys
import tempfile
import types
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fd', type=Path, required=True)
    parser.add_argument('--shim', type=Path, required=True, help='BootShim.bin built for the pong FD_BASE')
    parser.add_argument('--dtb', type=Path, required=True)
    parser.add_argument('--mkbootimg', type=Path, required=True, help='AOSP mkbootimg.py (fetched as text)')
    parser.add_argument('--ramdisk', type=Path, help='ramdisk payload; empty when omitted')
    parser.add_argument('-o', '--output', type=Path, required=True)
    args = parser.parse_args()

    fd, shim, dtb = args.fd.read_bytes(), args.shim.read_bytes(), args.dtb.read_bytes()
    if dtb[:4] != b'\xd0\x0d\xfe\xed':
        raise SystemExit(f'{args.dtb} is not a flattened device tree')
    if fd[0x28:0x2c] != b'_FVH':
        raise SystemExit(f'{args.fd} does not start with a firmware volume')
    # BootShim starts with `adr x1, _Payload`; anything the assembler puts after that label would shift the FD.
    adr = struct.unpack_from('<I', shim)[0]
    if ((adr >> 5 & 0x7ffff) << 2 | adr >> 29 & 3) != len(shim):
        raise SystemExit(f'{args.shim}: _Payload is not at the end of the shim')
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        kernel = work / 'kernel'
        kernel.write_bytes(gzip.compress(shim + fd, mtime=0) + dtb)
        ramdisk = args.ramdisk or work / 'ramdisk'
        if not args.ramdisk:
            ramdisk.write_bytes(b'')
        stub = types.ModuleType('gki.generate_gki_certificate')
        stub.generate_gki_certificate = lambda **_: sys.exit('GKI signing is not supported here')
        sys.modules['gki'] = types.ModuleType('gki')
        sys.modules['gki.generate_gki_certificate'] = stub
        sys.argv = ['mkbootimg.py', '--header_version', '4', '--kernel', str(kernel),
                    '--ramdisk', str(ramdisk), '--output', str(args.output)]
        runpy.run_path(str(args.mkbootimg), run_name='__main__')

    image = args.output.read_bytes()
    magic, kernel_size, ramdisk_size, os_word, header_size = struct.unpack_from('<8s4I', image, 0)
    version = struct.unpack_from('<I', image, 40)[0]
    assert magic == b'ANDROID!' and version == 4 and header_size == 1584, (magic, version, header_size)
    # --os_version/--os_patch_level are left out: mkbootimg then writes 0 (a patch level cannot encode 0).
    assert os_word == 0, f'os_version/os_patch_level word is 0x{os_word:x}, ABL wants 0'
    print(f'{args.output}: {len(image)} bytes, v4, kernel {kernel_size}, ramdisk {ramdisk_size}, '
          f'os word 0, sha256 {hashlib.sha256(image).hexdigest()}')


if __name__ == '__main__':
    main()
