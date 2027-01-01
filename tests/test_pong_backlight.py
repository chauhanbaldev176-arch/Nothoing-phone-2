"""The backlight driver must accept the board values that our own boot image sends."""
import json
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]


class Backlight(unittest.TestCase):
    def test_driver_accepts_configured_board(self):
        script = (DEVICE / 'scripts/build-pong-ios27-bootimg.py').read_text()
        packed = re.search(r"\('diting-dsi-backlight', (struct\.pack\(.*?\['version'\]\))\)", script, re.S)[1]
        backlight = json.loads((DEVICE / 'configs/pong-display-sm8475.json').read_text())['brightness']
        data = eval(packed, {'struct': struct, 'backlight': backlight})
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 't.cpp'
            source.write_text('#include "DitingBacklightProtocol.h"\n#include <string.h>\nint main() {'
                              'const unsigned char d[] = {' + ','.join(map(str, data)) + '};'
                              'DitingBrightness::Board b; if (sizeof d != sizeof b) return 2; memcpy(&b, d, sizeof b);'
                              'return !(DitingBrightness::validBoard(b) && DitingBrightness::clamp(b, 1) == 10);}\n')
            subprocess.run(['clang++-21', '-std=c++17', '-I', str(DEVICE / 'drivers/DitingPower'),
                            str(source), '-o', tmp + '/t'], check=True)
            self.assertEqual(subprocess.run([tmp + '/t']).returncode, 0)


if __name__ == '__main__':
    unittest.main()
