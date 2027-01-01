#!/usr/bin/env python3
"""Puts the iOS/Android menu in front of Android's kernel, and packs iOS for it.

  build.py menu BOOT_A OUT [--map PIECES]   BOOT_A: this phone's own boot_a. OUT: the same image with the menu; whole partition, for flashing or
                                            `fastboot boot`. PIECES: map of the boot file (install.py boot writes it); without it only Android starts.
  build.py ios IMAGE OUT --id HEX32         IMAGE: pong-ios27-storage.img. OUT: the boot file, read by the menu.
"""
import argparse
import functools
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOM, MAP_AT, BLOCK = 0x200000, 0x1f0000, 4096
FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans%s.ttf'
WORDS = [('kTitle', 'Choose a system', 64, ''), ('kIos', 'iOS', 88, '-Bold'), ('kAndroidName', 'Android', 88, '-Bold'),
         ('kSoon', 'Starts by itself in', 40, ''), ('kHint', 'Volume keys: choose     Power key: start', 40, ''),
         ('kStartingIos', 'Starting iOS', 72, ''), ('kNotInstalled', 'iOS is not installed here', 56, ''),
         ('kNoStorage', 'iOS could not be read', 56, '')]


def art():
    from PIL import Image, ImageDraw, ImageFont
    out, pixels = [], bytearray()     # all pictures in one array, by offset: this program runs wherever it is put and nobody relocates it

    def draw(text, size, weight, wide=None):
        font = ImageFont.truetype(FONT % weight, size)
        left, _, right, _ = font.getbbox(text)
        w, h = wide or right - left, sum(font.getmetrics())
        picture = Image.new('L', (w, h))
        ImageDraw.Draw(picture).text(((w - right - left) // 2 if wide else -left, 0), text, font=font, fill=255)
        pixels.extend(picture.tobytes())
        return f'{{{w}, {h}, {len(pixels) - w * h}}}'
    for name, *word in WORDS:
        out.append(f'constexpr Art {name} = {draw(*word)};')
    digits = [draw(str(n), 120, '-Bold', 90) for n in range(10)]
    out.append('constexpr Art kDigits[] = {' + ','.join(digits) + '};')
    return '\n'.join(['#pragma once', 'struct Art {unsigned wide, high, at;};',
                      f'constexpr uint8_t kAlpha[] = {{{",".join(map(str, pixels))}}};', *out]) + '\n'


@functools.cache
def compiled(test=False, ios_first=False):
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        (t / 'art.h').write_text(art())
        common = ['--target=aarch64-none-elf', '-ffreestanding', '-nostdlib', '-Os', '-fpie', '-fvisibility=hidden', '-mgeneral-regs-only', '-mstrict-align',
                  '-fno-exceptions', '-fno-rtti', '-fwrapv', '-fno-stack-protector', '-ffunction-sections', '-Wall', '-Werror', '-I', str(t)]
        subprocess.run(['clang++', *common, '-std=c++20', *(['-DMENU_TEST'] if test else []), *(['-DMENU_IOS_FIRST'] if ios_first else []), '-c', HERE / 'menu.cpp', '-o', t / 'menu.o'], check=True)
        subprocess.run(['clang', *common[:3], '-c', HERE / 'start.S', '-o', t / 'start.o'], check=True)
        subprocess.run(['ld.lld', '-pie', '--no-dynamic-linker', '--gc-sections', '-e', 'image_start', '-T', HERE / 'menu.ld', t / 'start.o', t / 'menu.o', '-o', t / 'menu'], check=True)
        elf = (t / 'menu').read_bytes()
        sections = subprocess.run(['llvm-readelf', '-SrW', t / 'menu'], check=True, capture_output=True, text=True).stdout
        if 'R_AARCH64' in sections:
            raise SystemExit('the menu needs relocation:\n' + sections)
        subprocess.run(['llvm-objcopy', '-O', 'binary', t / 'menu', t / 'bin'], check=True)
        flat = (t / 'bin').read_bytes()
    assert elf[:4] == b'\x7fELF' and flat[56:60] == b'ARMd' and len(flat) <= MAP_AT
    return flat


def in_front(kernel, pieces=None, ident=bytes(16), test=False, ios_first=False):
    """The menu, then `kernel` 2 MiB further on: a place an arm64 kernel may be started from as it is."""
    if kernel[56:60] != b'ARMd' or struct.unpack_from('<Q', kernel, 8)[0]:
        raise SystemExit('not a plain arm64 kernel')
    menu = bytearray(compiled(test, ios_first).ljust(ROOM, b'\0'))
    struct.pack_into('<Q', menu, 16, ROOM + struct.unpack_from('<Q', kernel, 16)[0])
    if pieces:
        blob = b'PONGBMAP' + ident + struct.pack('<II', len(pieces), 0) + b''.join(struct.pack('<QQ', *p) for p in pieces)
        if len(blob) > ROOM - MAP_AT or len(pieces) > 4000:
            raise SystemExit('too many pieces')
        menu[MAP_AT:MAP_AT + len(blob)] = blob
    return bytes(menu) + kernel


def up(n):
    return (n + BLOCK - 1) // BLOCK * BLOCK


def with_menu(boot, pieces=None, ident=bytes(16), ios_first=False):
    if boot[:8] != b'ANDROID!' or struct.unpack_from('<I', boot, 40)[0] != 4:
        raise SystemExit('not a version 4 boot image')
    size, disk = struct.unpack_from('<II', boot, 8)
    if boot[BLOCK + 64:BLOCK + ROOM].find(b'PONGBMAP') >= 0 or struct.unpack_from('<I', boot, 1580)[0]:
        raise SystemExit('this image has the menu already, or a boot signature')
    kernel = in_front(boot[BLOCK:BLOCK + size], pieces, ident, ios_first=ios_first)
    at = BLOCK + up(size)
    out = bytearray(boot[:BLOCK]) + kernel.ljust(up(len(kernel)), b'\0') + boot[at:at + up(disk)]
    struct.pack_into('<I', out, 8, len(kernel))
    # Verified Boot data: an unlocked phone starts an image that does not match it, but not one where it cannot be read. Moved, not changed.
    if boot[-64:-60] == b'AVBf':
        original, where, length = struct.unpack_from('>QQQ', boot, len(boot) - 64 + 12)
        if boot[where:where + 4] != b'AVB0':
            raise SystemExit('no verified boot data where the footer says')
        footer, begin = bytearray(boot[-64:]), len(out)
        struct.pack_into('>QQ', footer, 12, begin, begin)
        out += boot[where:where + length]
        if len(out) > len(boot) - 64:
            raise SystemExit('too big for the partition')
        out = out.ljust(len(boot) - 64, b'\0') + footer
    if len(out) > len(boot):
        raise SystemExit('too big for the partition')
    return bytes(out)


def boot_file(image, ident):
    if image[:8] != b'ANDROID!' or len(ident) != 16:
        raise SystemExit('not our iOS image')
    size, disk = struct.unpack_from('<II', image, 8)
    uefi = zlib.decompressobj(31).decompress(image[BLOCK:BLOCK + size])
    at = BLOCK + up(size)
    data = image[at:at + disk]
    if uefi[56:60] != b'ARMd' or data[:8] != b'PONGFAT1':
        raise SystemExit('not our iOS image')
    head = b'PONGBOOT' + ident + struct.pack('<IIQ', len(uefi), zlib.crc32(uefi), len(data))
    head += struct.pack('<II', zlib.crc32(head), 0)
    return head.ljust(BLOCK, b'\0') + uefi.ljust(up(len(uefi)), b'\0') + data.ljust(up(len(data)), b'\0')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('what', choices=('menu', 'ios'))
    p.add_argument('source', type=Path)
    p.add_argument('out', type=Path)
    p.add_argument('--map', type=Path)
    p.add_argument('--ios-first', action='store_true', help='for trials: iOS is what starts by itself')
    p.add_argument('--id', type=bytes.fromhex)
    a = p.parse_args()
    if a.what == 'ios':
        a.out.write_bytes(boot_file(a.source.read_bytes(), a.id))
    else:
        found = a.map.read_text().split('\n') if a.map else []        # id, then "LBA BLOCKS" a line
        a.out.write_bytes(with_menu(a.source.read_bytes(), [tuple(map(int, line.split())) for line in found[1:] if line],
                                    bytes.fromhex(found[0]) if found else bytes(16), a.ios_first))
