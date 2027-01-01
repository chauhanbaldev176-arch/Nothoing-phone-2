#!/usr/bin/env python3
"""The iOS/Android menu (tools/menu) in an emulated phone: which system starts, with what, and that Android gets everything as the loader left it."""
import importlib.util, os, shutil, struct, subprocess, sys, tempfile, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('menu_build', root / 'tools/menu/build.py')
b = importlib.util.module_from_spec(spec); spec.loader.exec_module(b)
try:
    import PIL                                                                      # noqa: F401
except ImportError:
    raise SystemExit('needs Pillow')

def asm(text):
    with tempfile.TemporaryDirectory() as t:
        Path(t, 'a.s').write_text(text)
        subprocess.run(['clang', '--target=aarch64-none-elf', '-c', t + '/a.s', '-o', t + '/a.o'], check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.text', t + '/a.o', t + '/a'], check=True)
        return Path(t, 'a').read_bytes()

def kernel(mark):                  # says who it is and what it was given, at 0x62000000
    return asm(f'''b 1f; .long 0; .quad 0, 0x2d10000, 0xa, 0, 0, 0; .ascii "ARMd"; .long 0
1: ldr x9, =0x62000000; stp x0, x1, [x9]; stp x2, x3, [x9, #16]; mrs x10, sctlr_el1; adr x11, 1b; stp x10, x11, [x9, #32]
   mov x12, #{mark}; str x12, [x9, #48]; dsb sy
2: wfi; b 2b''')

def tree(start, end, chosen=True):
    names = b'linux,initrd-start\0linux,initrd-end\0'
    prop = lambda at, v: struct.pack('>3IQ', 3, 8, at, v)
    body = struct.pack('>2I', 1, 0) + b'\0\0\0\1' + b'memory\0\0' + struct.pack('>I', 2)
    if chosen:
        body += b'\0\0\0\1' + b'chosen\0\0' + prop(19, end) + prop(0, start) + struct.pack('>I', 2)
    body += struct.pack('>2I', 2, 9)
    return struct.pack('>10I', 0xd00dfeed, 56 + len(body) + len(names), 56, 56 + len(body), 40, 17, 16, 0, len(names), len(body)) + bytes(16) + body + names

IDENT = bytes(range(16))
uefi, disk = kernel(0x105).ljust(3145904, b'\x5a'), b'PONGFAT1' + os.urandom(5 << 20)
gz = zlib.compressobj(1, wbits=31); gz = gz.compress(uefi) + gz.flush() + b'appended tree'
ours = bytearray(4096); ours[:8] = b'ANDROID!'; struct.pack_into('<II', ours, 8, len(gz), len(disk)); struct.pack_into('<I', ours, 40, 4)
ours += gz.ljust(b.up(len(gz)), b'\0') + disk
good = b.boot_file(bytes(ours), IDENT)
PIECES = [(700, 3), (100, 500), (2000, 40), (3000, 5000)]                          # out of order, as f2fs may give them

def storage(data):
    flash, at = bytearray(8100 * 4096), 0
    for lba, blocks in PIECES:
        flash[lba * 4096:(lba + blocks) * 4096] = data[at:at + blocks * 4096].ljust(blocks * 4096, b'\0'); at += blocks * 4096
    return bytes(flash)

android = kernel(0xad)
def run(name, keys, flash=None, pieces=PIECES, dtb=None, tail=b'', seconds=6, damage=None, shot=None):
    """(mark, x0..x3, sctlr, pc) of what was started, or None after a restart; plus memory reads."""
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        image = bytearray(b.in_front(android, pieces, IDENT, test=True))
        if damage:
            damage(image)
        dtb = dtb or tree(0xb7000000, 0xb7100000)
        files = {'image': (0xa8000000, image), 'dtb': (0xb6e00000, dtb), 'keys': (0x60000000, b''.join(struct.pack('<2I', *k) for k in keys) + bytes(8)),
                 'tail': (0xb7100000 - 0x10000, tail.ljust(0x10000, b'\0')),
                 'stub': (0x50000000, asm('ldr x0,=0xb6e00000; mov x1,#11; mov x2,#12; mov x3,#13; ldr x4,=0xa8000000; br x4'))}
        if flash:
            files['flash'] = (0x100000000, flash)
        args = []
        for n, (at, data) in files.items():
            (t / n).write_bytes(data); args += ['-device', f'loader,file={t / n},addr={at:#x},force-raw=on']
        script = f'pmemsave 0x62000000 56 "{t}/said"\npmemsave 0xb8000000 {1080 * 2412 * 4} "{t}/screen"\npmemsave 0xa8000000 0x400000 "{t}/low"\npmemsave 0xb7000000 0xfff000 "{t}/high"\n'
        q = subprocess.Popen(['qemu-system-aarch64', '-M', 'virt', '-cpu', 'cortex-a72', '-m', '4128M', '-display', 'none', '-serial', 'null', '-no-reboot',
                              '-monitor', 'stdio', *args, '-device', 'loader,addr=0x50000000,cpu-num=0'], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        try:
            q.wait(seconds)
            return None
        except subprocess.TimeoutExpired:
            q.communicate(script + 'quit\n', timeout=30)
        if shot:
            shutil.copy(t / 'screen', shot)
        said = struct.unpack('<7Q', (t / 'said').read_bytes())
        return said, (t / 'low').read_bytes(), (t / 'high').read_bytes()

HERE_IS_ANDROID = lambda r: r and r[0][6] == 0xad and r[0][:4] == (0xb6e00000, 11, 12, 13) and r[0][5] == 0xa8200040 and not r[0][4] & 0x1005
def ios_started(r):
    if not r or r[0][6] != 0x105 or r[0][1:4] != (0, 0, 0) or r[0][5] != 0xa8000040 or r[0][4] & 0x1005: return False
    start = 0xb7fff000 - b.up(len(disk))
    seen = r[2][start - 0xb7000000:][:len(disk)] if start >= 0xb7000000 else None
    where = r[0][0] - 0xb7000000
    return r[0][0] == start - 0x200000 and r[1][:len(uefi)] == uefi and seen == disk and r[2][where:].startswith(tree(start, start + len(disk)))

VOL, POWER = 2, 1
pick = [(300, 4), (400, 0), (600, POWER), (700, 0)]
broken = bytearray(good); broken[4096 + 100000] ^= 1
def no_map(image): image[b.MAP_AT:b.MAP_AT + 8] = bytes(8)
cases = {
    'nobody touches it: Android':          (lambda: run('a', [], seconds=23), HERE_IS_ANDROID),
    'power key: Android':                  (lambda: run('b', [(300, POWER), (400, 0)]), HERE_IS_ANDROID),
    'power key held since power-on':       (lambda: run('c', [(1, POWER)], seconds=5, shot=sys.argv[1] if len(sys.argv) > 1 else None), lambda r: r and r[0][6] == 0),
    'volume twice, power: Android':        (lambda: run('d', [(300, 4), (400, 0), (500, VOL), (600, 0), (700, POWER)]), HERE_IS_ANDROID),
    'only charging: no menu':              (lambda: run('e', [(1, 0)], tail=b'x=1\nandroidboot.mode = "charger"\n', seconds=3), HERE_IS_ANDROID),
    'a normal start is not charging':      (lambda: run('f', [(1, 0)], tail=b'androidboot.mode = "normal"\n', seconds=3), lambda r: r and r[0][6] == 0),
    'keys cannot be read: Android':        (lambda: run('g', [(200, 0xffffffff)]), HERE_IS_ANDROID),
    'iOS':                                 (lambda: run('h', pick, storage(good), seconds=9, shot=sys.argv[2] if len(sys.argv) > 2 else None), ios_started),
    'iOS is damaged: message, restart':    (lambda: run('i', pick, storage(bytes(broken)), seconds=16), lambda r: r is None),
    'files gone: message, restart':        (lambda: run('j', pick, storage(bytes(4096)), seconds=16), lambda r: r is None),
    'never installed: message, restart':   (lambda: run('k', pick, storage(good), damage=no_map, seconds=16), lambda r: r is None),
    'no RAM disk in the tree: restart':    (lambda: run('l', pick, storage(good), dtb=tree(0, 0, False), seconds=16), lambda r: r is None),
}
# The image around it: Android's parts as they were, the verified boot data moved with its footer.
parts = os.urandom(1000).ljust(4096, b'\0')
part = bytearray(4096) + android.ljust(b.up(len(android)), b'\0') + parts + b'AVB0' + os.urandom(508)
part[:8] = b'ANDROID!'; struct.pack_into('<II', part, 8, len(android), 1000); struct.pack_into('<I', part, 40, 4)
where = len(part) - 512
part = bytes(part).ljust((8 << 20) - 64, b'\0') + struct.pack('>4s2I3Q28x', b'AVBf', 1, 0, where, where, 512)
new = b.with_menu(part, PIECES, IDENT)
size = struct.unpack_from('<I', new, 8)[0]
_, _, _, original, moved, length = struct.unpack('>4s2I3Q28x', new[-64:])
assert len(new) == len(part) and size == len(android) + b.ROOM and new[4096 + b.ROOM:][:len(android)] == android
assert new[4096 + b.up(size):][:4096] == parts and original == moved and new[moved:moved + length] == part[where:where + 512]
assert struct.unpack_from('<Q', new, 4096 + 16)[0] == 0x2d10000 + b.ROOM
try:
    b.with_menu(new)
except SystemExit:
    pass
else:
    raise AssertionError('a second menu in front of the first')

with ThreadPoolExecutor(6) as pool:
    results = {n: pool.submit(f) for n, (f, _) in cases.items()}
bad = [n for n, (_, ok) in cases.items() if not ok(results[n].result())]
for n in bad:
    r = results[n].result(); print('WRONG:', n, r and [hex(v) for v in r[0]])
assert not bad
print(f'OK: {len(cases)} starts')
