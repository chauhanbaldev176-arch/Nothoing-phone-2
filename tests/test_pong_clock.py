#!/usr/bin/env python3
"""The time iOS starts with (drivers/NativeHid27/PongClock.h; needs cc)."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
MADE = 1798200000           # an image made in December 2026
OFFSET = MADE - 5_000_000   # what Android adds to a counter that stood at 5,000,000 then


class Clock(unittest.TestCase):
    def test_choice(self):
        cases = [
            ((MADE, 0, 0), MADE),                               # no PMIC reading
            ((MADE, 5_000_100, 0), MADE),                       # nobody gave the offset
            ((MADE, 5_000_100, OFFSET), MADE + 100),            # right
            ((MADE, 90, OFFSET), MADE),                         # counter restarted: battery was empty
            ((MADE, 0xffffffff, OFFSET), MADE),                 # nonsense
            ((MADE, 5_000_100, 2**64 - 1), MADE),
            ((0, 5_000_100, OFFSET), 0),                        # no image time to check against
        ]
        main = '#include "PongClock.h"\n#include <stdio.h>\nint main(void){' + ''.join(
            f'printf("%llu\\n",(unsigned long long)pong_clock_start({a}ull,{b}u,{c}ull));' for (a, b, c), _ in cases) + '}'
        with tempfile.TemporaryDirectory() as work:
            src = pathlib.Path(work, 't.c')
            src.write_text(main)
            subprocess.run(['cc', '-Wall', '-Werror', '-I', ROOT / 'drivers/NativeHid27', '-o', work + '/t', src], check=True)
            out = subprocess.run([work + '/t'], check=True, capture_output=True, text=True).stdout.split()
        self.assertEqual([int(v) for v in out], [want for _, want in cases])


if __name__ == '__main__':
    unittest.main()
