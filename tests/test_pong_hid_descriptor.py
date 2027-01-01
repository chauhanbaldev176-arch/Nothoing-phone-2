#!/usr/bin/env python3
"""The buttons' HID descriptor: no keyboard, and report 2 as buttonsAction sends it (needs cc)."""
import pathlib
import re
import subprocess
import tempfile
import unittest

SOURCE = pathlib.Path(__file__).resolve().parents[1] / 'drivers/NativeHid27/NativeHidInput27.cpp'


def arrays():
    text = SOURCE.read_text()
    text = text[text.index('// Report 2:'):text.index('#define TOUCH_FINGERS')]
    names = re.findall(r'static const unsigned char (\w+)\[\]', text)
    main = '#include <stdio.h>\n' + text + 'int main(void){' + ''.join(
        f'printf("{n} ");for(unsigned i=0;i<sizeof {n};i++)printf("%02x",{n}[i]);puts("");' for n in names) + '}'
    with tempfile.TemporaryDirectory() as work:
        c = pathlib.Path(work, 'd.c')
        c.write_text(main)
        subprocess.run(['cc', '-o', work + '/d', str(c)], check=True)
        out = subprocess.run([work + '/d'], check=True, capture_output=True, text=True).stdout
    return {n: bytes.fromhex(h) for n, h in (line.split() for line in out.splitlines())}


def walk(data):
    """({report: [(usage page, usages, bits, constant)]}, [application collections])"""
    state, usages, reports, top, depth, i = {'page': 0, 'id': 0}, [], {}, [], 0, 0
    while i < len(data):
        head = data[i]
        size = (0, 1, 2, 4)[head & 3]
        value = int.from_bytes(data[i + 1:i + 1 + size], 'little')
        i += 1 + size
        tag = head & 0xfc
        if tag == 0x04: state['page'] = value
        elif tag == 0x74: state['bits'] = value
        elif tag == 0x94: state['count'] = value
        elif tag == 0x84: state['id'] = value
        elif tag in (0x08, 0x18, 0x28): usages.append(value)
        elif tag == 0xa0:
            if depth == 0: top.append((state['page'], usages[-1]))
            depth, usages = depth + 1, []
        elif tag == 0xc0: depth -= 1
        elif tag == 0x80:
            reports.setdefault(state['id'], []).append((state['page'], tuple(usages), state['bits'] * state['count'], value & 1))
            usages = []
    assert depth == 0 and i == len(data)
    return reports, top


class Descriptor(unittest.TestCase):
    def test_buttons(self):
        found = arrays()
        buttons = [(0x0c, (0x40, 0x30, 0xe9, 0xea), 4, 0), (0x0c, (), 4, 1)]
        reports, top = walk(found['descriptor'])
        self.assertEqual((reports, top), ({2: buttons}, [(0x0c, 1)]))
        # AppleUserHIDEventDriver matches on pages 12 and 13, so touch must stay a digitizer beside the buttons.
        reports, top = walk(found['descriptor'] + found['touchDescriptor'])
        self.assertEqual((sorted(reports), top), ([2, 3], [(0x0c, 1), (0x0d, 4)]))
        reports, top = walk(found['keyboardDescriptor'])
        self.assertEqual((reports[2], top), (buttons, [(1, 6)]))


if __name__ == '__main__':
    unittest.main()
