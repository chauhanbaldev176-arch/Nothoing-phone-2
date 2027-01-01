#!/usr/bin/env python3
"""tools/storage/install.py against a pretend userdata: what it writes lands in iOS's blocks and nowhere else."""
import re, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools/storage'))
import install, pongmap
pieces = [(40, 3), (10, 1), (90, 2)]
words = install.table(pieces, '/dev/x').split()
rows = [words[i:i + 5] for i in range(0, len(words), 5)]
disk, image = bytearray(b'A' * 512 * 8 * 100), bytes(range(1, 7)) * 0 + b''.join(bytes([n]) * 4096 for n in range(1, 7))
end = 0
for kind, start, count, device, offset in rows:
    assert kind == 'linear' and device == '/dev/x' and int(start) == end        # no gaps, in file order
    end += int(count)
    disk[int(offset) * 512:(int(offset) + int(count)) * 512] = image[int(start) * 512:end * 512]
assert end * 512 == len(image)
owner = {b: n for n, b in enumerate([40, 41, 42, 10, 90, 91], 1)}
assert all(disk[b * 4096:(b + 1) * 4096] == bytes([owner.get(b, 65)]) * 4096 for b in range(100))
assert install.samples(pieces) == [(0, 40), (2, 42), (3, 10), (4, 90), (5, 91)]
m = install.build_map({'os': (0, [(100, 5)]), 'systemos': (0, [(200, 5)]), 'data': (0, [(300, 5)]), 'stamp': (4096, [(400, 1)])}, bytes(16))
assert pongmap.struct.unpack_from('<Q', m, 24)[0] == install.FIRST

good = f'''part sda13 {install.FIRST * 8} {(install.LAST - install.FIRST + 1) * 8} 8:13
table 0-471772568: default-key aes-xts-plain64 - 0 8:13 0 4 allow_discards
pin 1
free {200 << 18} 4096
board Pong
battery 80
exists no
'''
class P:
    def stat(self): return type('S', (), {'st_size': 11 << 30})
install.IMAGES = {n: P() for n in ('os', 'systemos', 'data')}
def refused(text, **k):
    install.root = lambda *a, **b: text
    try: install.check(**k)
    except SystemExit: return True
assert not refused(good)
for old, new in (('sda13', 'sda14'), (str(install.FIRST * 8), '8'), ('8:13 0 4', '8:13 64 4'), ('0 8:13', '0 8:14'), ('pin 1', 'pin 0'),
                 (f'free {200 << 18} 4096', f'free {40 << 18} 4096'), ('battery 80', 'battery 20'), ('exists no', 'exists yes'), ('default-key', 'linear')):
    assert old in good and refused(good.replace(old, new, 1)), old
assert not refused(good.replace('exists no', 'exists yes'), fresh=False)
source = Path(install.__file__).read_text()
assert not re.search(r'of=/dev/block', source)      # raw writes only through the dm device
assert 's/[0-9a-fA-F]{32,}/KEY/g' in source.replace('{{', '{').replace('}}', '}')    # the disk key stays on the phone
print('OK')

# write() against a pretend phone whose link drops twice: every piece lands, is read back, and a second run has nothing left to do
import hashlib, json, tempfile
with tempfile.TemporaryDirectory() as work:
    W = Path(work); install.WORK, install.PIECE = W, 8192
    parts = {'os': bytes([1]) * 20480, 'systemos': bytes([2]) * 4096, 'data': bytes(16384) + bytes([3]) * 4096}
    install.IMAGES = {}
    for n, b in parts.items(): (W / n).write_bytes(b); install.IMAGES[n] = W / n
    (W / 'install.json').write_text(json.dumps({'id': '00' * 16, 'done': {}, 'written': False}))
    maps = {n: (len(b), [(100, len(b) // 4096)]) for n, b in parts.items()} | {'stamp': (4096, [(400, 1)])}
    dev, drops, sent = {n: bytearray(v[0]) for n, v in maps.items()}, [3, 9], []
    install.verify = lambda need_written=True: (json.loads((W / 'install.json').read_text()), maps)
    install.time.sleep = lambda s: None
    class R: stdout = b'device\n'
    install.subprocess = type('S', (), {'run': staticmethod(lambda *a, **k: R), 'SubprocessError': install.subprocess.SubprocessError,
                                        'TimeoutExpired': install.subprocess.TimeoutExpired})
    def phone(script, data=None):
        n = re.search(r'pong-ios-(\w+)', script)[1]
        sent.append(script)
        if len(sent) in drops: raise SystemExit('phone: failed (255)')
        if m := re.search(r'dd if=/dev/zero of=\$P bs=4096 seek=(\d+) count=(\d+)', script): data = bytes(int(m[2]) * 4096)
        else: m = re.search(r'dd of=\$P bs=4096 seek=(\d+)', script)
        if m: dev[n][int(m[1]) * 4096:int(m[1]) * 4096 + len(data)] = data
        if m := re.search(r'dd if=\$P bs=4096 skip=(\d+) count=(\d+)', script):
            return hashlib.sha256(dev[n][int(m[1]) * 4096:(int(m[1]) + int(m[2])) * 4096]).hexdigest() + '  -\n'
        return ''
    install.root = lambda script, timeout=0: phone(script)
    install.send = lambda data, script, timeout=0: phone(script, data)
    install.write()
    assert all(dev[n] == b for n, b in parts.items()) and dev['stamp'] == pongmap.stamp_block(bytes(16))
    assert json.loads((W / 'install.json').read_text())['written'] and len(dev['os']) == 20480
    sent.clear(); drops.clear(); install.write()
    assert not any('dd ' in s for s in sent)
    assert all('dmctl getpath' in s for s in sent if 'of=$P' in s)
print('OK')
