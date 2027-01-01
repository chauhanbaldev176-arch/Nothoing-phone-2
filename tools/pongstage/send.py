#!/usr/bin/env python3
"""Drive PongStage.efi over fastboot: send the RAM root image into the XNU window, then boot.

RAM-only: the only command that goes to the phone's own bootloader (ABL) is `fastboot boot`.
Everything else (getvar, oem, stage) goes to PongStage, which writes RAM only. Any other
fastboot verb (flash, erase, set_active, ...) is refused by Fastboot.run().

  send.py [--boot-img pong-ramboot.img] [--window 7G] IMAGE    root image -> md0, then boot
  send.py [--boot-img pong-ramboot.img] [--window 7G] --window-test
                                                         no image: reserve, boot XNU (first test)
  send.py --self-test
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib

FASTBOOT = '/mnt/c/platform-tools/fastboot.exe'
CHUNK_MAX = 0x30000000          # 768 MiB, PONG_CHUNK_MAX in PongStageCore.h
ALLOWED = {'getvar', 'oem', 'stage', 'boot'}


def parse_size(text):
    """'7G', '7168M', '0x1C0000000' -> bytes"""
    m = re.fullmatch(r'(\d+)([KMG])', text.strip(), re.I)
    if m:
        return int(m.group(1)) << {'K': 10, 'M': 20, 'G': 30}[m.group(2).upper()]
    return int(text, 0)


def window_valid(size):
    """PongXnuBytesValid"""
    return 0x10000000 <= size <= 0x200000000 and size % 0x200000 == 0


def plan_chunks(total, chunk=CHUNK_MAX):
    """[(offset, length)] covering total bytes, each at most chunk"""
    if total <= 0 or not 0 < chunk <= CHUNK_MAX:
        raise ValueError('bad total or chunk size')
    return [(off, min(chunk, total - off)) for off in range(0, total, chunk)]


def crc32_file(path, offset=0, length=None, block=1 << 24):
    crc = 0
    with open(path, 'rb') as f:
        f.seek(offset)
        left = os.path.getsize(path) - offset if length is None else length
        while left:
            data = f.read(min(block, left))
            if not data:
                raise IOError(f'{path}: short read')
            crc = zlib.crc32(data, crc)
            left -= len(data)
    return crc


class Fastboot:
    def __init__(self, exe=FASTBOOT, serial=None, runner=None):
        self.exe, self.serial = exe, serial
        self.runner = runner or self._subprocess
        self.windows = exe.lower().endswith('.exe') and shutil.which('wslpath') is not None
        self.booted = False

    def _subprocess(self, argv):
        p = subprocess.run(argv, capture_output=True, text=True)
        return p.returncode, p.stdout + p.stderr

    def host_path(self, path):
        if not self.windows:
            return path
        return subprocess.run(['wslpath', '-w', path], check=True, capture_output=True, text=True).stdout.strip()

    def run(self, *args, check=True):
        # RAM-only guard: no verb that could write the phone; `boot` once, before PongStage runs.
        if args[0] not in ALLOWED or (args[0] == 'boot' and self.booted):
            raise RuntimeError(f'refused fastboot {args[0]}: RAM-only')
        self.booted |= args[0] == 'boot'
        argv = [self.exe] + (['-s', self.serial] if self.serial else []) + list(args)
        rc, out = self.runner(argv)
        for line in out.splitlines():
            if line.startswith('(bootloader)'):
                print(line)
        if check and rc != 0:
            raise RuntimeError(f'fastboot {" ".join(args)} failed: {out.strip()}')
        return rc, out

    def product(self):
        rc, out = self.run('getvar', 'product', check=False)
        m = re.search(r'product:\s*(\S+)', out)
        return m.group(1) if rc == 0 and m else None


def wait_for_pongstage(fb, seconds):
    end = time.monotonic() + seconds
    while True:
        product = fb.product()
        if product == 'pongstage':
            return
        if time.monotonic() > end:
            raise RuntimeError(f'PongStage not seen (product={product!r}); is the phone on its menu?')
        time.sleep(2)


def send_image(fb, image, chunk=CHUNK_MAX, tries=3, tmpdir=None):
    total, whole = os.path.getsize(image), crc32_file(image)
    print(f'image {image}: {total} bytes, crc32 {whole:08x}')
    fb.run('oem', f'ramdisk 0x{total:x} 0x{whole:08x}')
    with tempfile.TemporaryDirectory(dir=tmpdir) as tmp:
        part = os.path.join(tmp, 'chunk.bin')
        for off, length in plan_chunks(total, chunk):
            with open(image, 'rb') as src, open(part, 'wb') as dst:
                src.seek(off)
                left = length
                while left:
                    data = src.read(min(1 << 24, left))
                    dst.write(data)
                    left -= len(data)
            crc = crc32_file(part)
            for attempt in range(1, tries + 1):
                start = time.monotonic()
                fb.run('oem', f'chunk 0x{off:x} 0x{crc:08x}')
                rc, out = fb.run('stage', fb.host_path(part), check=False)
                if rc == 0:
                    secs = max(time.monotonic() - start, 1e-3)
                    print(f'chunk @0x{off:x} {length >> 20} MiB ok ({length / secs / 1e6:.1f} MB/s)')
                    break
                print(f'chunk @0x{off:x} attempt {attempt} failed: {out.strip()}')
            else:
                raise RuntimeError(f'chunk @0x{off:x} failed {tries} times')
    return total


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('image', nargs='?')
    ap.add_argument('--window-test', action='store_true', help='boot XNU in the window with no image')
    ap.add_argument('--window', type=parse_size, help='XNU window size (PongStage default 7G)')
    ap.add_argument('--boot-img', help='fastboot boot this image first (RAM only, never flashed)')
    ap.add_argument('--fastboot', default=FASTBOOT)
    ap.add_argument('-s', '--serial')
    ap.add_argument('--chunk', type=parse_size, default=CHUNK_MAX)
    ap.add_argument('--wait', type=int, default=120, help='seconds to wait for PongStage')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args(argv)
    if a.self_test:
        here = os.path.dirname(os.path.abspath(__file__))
        return subprocess.call([sys.executable, '-I', os.path.join(here, 'tests', 'test_send.py')])
    if bool(a.image) == a.window_test:
        ap.error('give IMAGE or --window-test')
    if a.window is not None and not window_valid(a.window):
        ap.error('--window: 256M..8G, 2 MiB aligned')
    fb = Fastboot(a.fastboot, a.serial)
    if a.boot_img:
        fb.run('boot', fb.host_path(os.path.abspath(a.boot_img)))
    wait_for_pongstage(fb, a.wait)
    if a.window is not None:
        fb.run('oem', f'window 0x{a.window:x}')
    fb.run('oem', 'memmap')
    if a.image:
        send_image(fb, a.image, a.chunk)
    fb.run('oem', 'boot')
    print('PongStage handed over to DarwinBoot')
    return 0


if __name__ == '__main__':
    sys.exit(main())
