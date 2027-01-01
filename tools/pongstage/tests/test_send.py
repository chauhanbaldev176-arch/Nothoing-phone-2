#!/usr/bin/env python3
"""Host tests for send.py (size/chunk math, RAM-only guard, the upload sequence against a fake
PongStage) and a check that DarwinBoot's copy of PongResident.h in patches/ramroot is identical."""
import os
import re
import sys
import tempfile
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.dirname(HERE)
sys.path.insert(0, TOOL)
import send  # noqa: E402


class FakePongStage:
    """Answers fastboot argv like PongStageCore.h would; fails the first stage of chunk fail_at."""

    def __init__(self, fail_at=None, product='pongstage'):
        self.log, self.fail_at, self.product = [], fail_at, product
        self.total = self.crc = None
        self.armed = None
        self.received = bytearray()

    def __call__(self, argv):
        args = argv[1:]
        self.log.append(args)
        if args[0] == 'boot':
            return 0, 'OKAY'
        if args[0] == 'getvar':
            return 0, f'{args[1]}: {self.product}\nFinished.'
        if args[0] == 'stage':
            off, crc = self.armed
            self.armed = None
            with open(args[1], 'rb') as f:
                data = f.read()
            if self.fail_at == off:
                self.fail_at = None
                return 1, 'FAILED (remote: chunk crc mismatch, resend)'
            assert off == len(self.received) and zlib.crc32(data) == crc
            self.received += data
            return 0, 'OKAY'
        assert args[0] == 'oem', args
        words = args[1].split()
        if words[0] == 'ramdisk':
            self.total, self.crc = int(words[1], 16), int(words[2], 16)
        elif words[0] == 'chunk':
            self.armed = (int(words[1], 16), int(words[2], 16))
        elif words[0] == 'boot':
            assert self.total is None or (len(self.received) == self.total and zlib.crc32(self.received) == self.crc)
        return 0, '(bootloader) free 0x840000000 + 0x240000000\nOKAY'


class SendTest(unittest.TestCase):
    def test_sizes(self):
        self.assertEqual(send.parse_size('7G'), 0x1C0000000)
        self.assertEqual(send.parse_size('7168M'), 0x1C0000000)
        self.assertEqual(send.parse_size('0x1C0000000'), 0x1C0000000)
        self.assertTrue(send.window_valid(0x1C0000000))
        self.assertFalse(send.window_valid(0x1C0000000 + 4096))
        self.assertFalse(send.window_valid(9 << 30))

    def test_plan(self):
        total = 3584 << 20
        plan = send.plan_chunks(total)
        self.assertEqual([length for _, length in plan], [768 << 20] * 4 + [512 << 20])
        self.assertEqual(plan[-1][0] + plan[-1][1], total)
        self.assertEqual(send.plan_chunks(1), [(0, 1)])
        with self.assertRaises(ValueError):
            send.plan_chunks(10, send.CHUNK_MAX + 1)
        with self.assertRaises(ValueError):
            send.plan_chunks(0)

    def test_ram_only_guard(self):
        fb = send.Fastboot('fastboot', runner=FakePongStage())
        for verb in ('flash', 'erase', 'flashing', 'set_active', 'reboot', 'update', 'format'):
            with self.assertRaises(RuntimeError):
                fb.run(verb, 'boot')
        fb.run('boot', 'x.img')
        with self.assertRaises(RuntimeError):
            fb.run('boot', 'x.img')       # only the first step may reach ABL

    def test_upload_with_retry(self):
        dev = FakePongStage(fail_at=4096 * 3)
        fb = send.Fastboot('fastboot', runner=dev)
        with tempfile.TemporaryDirectory() as tmp:
            image = os.path.join(tmp, 'root.img')
            data = os.urandom(4096 * 7 + 123)
            with open(image, 'wb') as f:
                f.write(data)
            self.assertEqual(send.send_image(fb, image, chunk=4096 * 3, tmpdir=tmp), len(data))
        self.assertEqual(bytes(dev.received), data)
        stages = [a for a in dev.log if a[0] == 'stage']
        self.assertEqual(len(stages), 4)    # 3 chunks + 1 resend
        self.assertEqual(dev.log[0], ['oem', f'ramdisk 0x{len(data):x} 0x{zlib.crc32(data):08x}'])

    def test_main_window_test(self):
        dev = FakePongStage()
        orig = send.Fastboot._subprocess
        send.Fastboot._subprocess = lambda self, argv: dev(argv)
        try:
            self.assertEqual(send.main(['--fastboot', 'fastboot', '--window', '4G', '--window-test']), 0)
        finally:
            send.Fastboot._subprocess = orig
        self.assertEqual([a for a in dev.log if a[0] == 'oem'],
                         [['oem', 'window 0x100000000'], ['oem', 'memmap'], ['oem', 'boot']])

    def test_main_refuses_abl(self):
        dev = FakePongStage(product='pong')
        orig = send.Fastboot._subprocess
        send.Fastboot._subprocess = lambda self, argv: dev(argv)
        try:
            with self.assertRaises(RuntimeError):
                send.main(['--fastboot', 'fastboot', '--wait', '0', '--window-test'])
        finally:
            send.Fastboot._subprocess = orig
        self.assertTrue(all(a[0] == 'getvar' for a in dev.log))   # nothing but getvar reached ABL

    def test_header_copy_in_darwinboot_patch(self):
        with open(os.path.join(TOOL, '../../patches/ramroot/0001-darwinboot-pongstage-resident-root.patch')) as f:
            patch = f.read()
        body = patch.split('+++ b/DarwinBootPkg/Driver/PongResident.h\n', 1)[1]
        body = re.sub(r'^@@.*\n', '', body, count=1)
        copy = ''.join(line[1:] + '\n' for line in body.split('\n') if line.startswith('+'))
        with open(os.path.join(TOOL, 'PongResident.h')) as f:
            self.assertEqual(copy, f.read())


if __name__ == '__main__':
    unittest.main()
