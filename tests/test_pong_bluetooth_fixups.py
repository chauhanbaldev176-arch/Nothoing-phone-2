#!/usr/bin/env python3
"""pong_bt=3 alone brings bluetoothd's text fixups; each has the kernel's form, says what its comment says, and fits the real file."""
import importlib.util, os, tomllib
from pathlib import Path
root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bootimg', root / 'scripts/build-pong-ios27-bootimg.py')
b = importlib.util.module_from_spec(spec); spec.loader.exec_module(b)

for args, want in (([], False), (['pong_bt=1'], False), (['pong_bt=2'], False), (['pong_bt=3'], True),
                   (['pong_bt=3', 'pong_bt=0'], False), (['pong_bt_baud=3'], False)):
    assert b.hands_over_bluetooth(args) is want, args

entries = tomllib.loads((root / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())['bluetooth']['text_fixups']
assert b.text_fixups(entries).split(b'\0') == [e.encode() for e in entries] + [b'']
for bad in ('x,0,00,0000', 'x,3fff,0000,0000', 'x,0,' + '00' * 17 + ',' + '00' * 17, ',0,00,00'):
    try:
        b.text_fixups([bad])
    except ValueError:
        continue
    raise AssertionError('accepted ' + bad)

fixups = {int(o, 16): (bytes.fromhex(a), bytes.fromhex(r)) for _, o, a, r in (e.split(',') for e in entries)}
word = lambda value: value.to_bytes(4, 'little')
movz = lambda register, value: word(0x52800000 | value << 5 | register)   # mov wREGISTER, #VALUE
assert fixups[0x576850][1] == movz(0, 0)
assert fixups[0x51931c][1] == word(0xd503201f)                            # nop
assert fixups[0x519330] == (movz(1, 2002), movz(1, 20))
assert fixups[0x4dd7c0][1] == movz(0, 0) + word(0xd65f03c0)               # mov w0, #0; ret

# Apple's file is not in the repository: PONG_BLUETOOTHD=FILE checks the offsets against it.
if real := os.environ.get('PONG_BLUETOOTHD'):
    data = Path(real).read_bytes()
    for offset, (original, _) in fixups.items():
        assert data[offset:offset + len(original)] == original, hex(offset)
print('OK')
