"""libponggnss's gnss::Device against Apple's: the same 62 functions, each signed the way gpsd checks it. Needs the built library and iOS's
shared cache (both stay on this PC); skips without them. usage: test_pong_gnss_library.py [LIBRARY]"""
import struct
import sys
from pathlib import Path

HOME = Path.home() / 'hakios'
LIBRARY = Path(sys.argv[1]) if len(sys.argv) > 1 else HOME / 'work/gps/libponggnss.dylib'
CACHE = HOME / 'build/cache'


def ours(data):
    """The authenticated pointers of __DATA_CONST in order, from the chained fixups: file offset -> (diversity, address diversity, key)."""
    count, at, segments, chains = struct.unpack_from('<I', data, 16)[0], 32, [], None
    for _ in range(count):
        command, size = struct.unpack_from('<II', data, at)
        if command == 0x19:
            segments.append(struct.unpack_from('<4Q', data, at + 24))
        if command == 0x80000034:
            chains = struct.unpack_from('<I', data, at + 8)[0]
        at += size
    starts = chains + struct.unpack_from('<I', data, chains + 4)[0]
    found = {}
    for i in range(struct.unpack_from('<I', data, starts)[0]):
        offset = struct.unpack_from('<I', data, starts + 4 + 4 * i)[0]
        if not offset:
            continue
        _, page, form, _, _, pages = struct.unpack_from('<IHHQIH', data, starts + offset)
        assert form in (1, 12), form  # arm64e, arm64e userland 24
        for p in range(pages):
            first = struct.unpack_from('<H', data, starts + offset + 22 + 2 * p)[0]
            here = segments[i][2] + p * page + first
            while first != 0xffff:
                value = struct.unpack_from('<Q', data, here)[0]
                if value >> 63:
                    found[here] = (value >> 32 & 0xffff, value >> 48 & 1, value >> 49 & 3)
                step = value >> 51 & 0x7ff
                if not step:
                    break
                here += 8 * step
    return found


def apples(name):
    """The data segments of one library of the shared cache."""
    files, maps = {}, []
    for path in sorted(CACHE.glob('dyld_shared_cache_arm64e*')):
        if ':' in path.name:
            continue
        f = files[path] = path.open('rb')
        head = f.read(0x1d0)
        if head[:4] != b'dyld':
            continue
        at, count = struct.unpack_from('<II', head, 16)
        f.seek(at)
        maps += [struct.unpack_from('<QQQ', f.read(32)) + (f,) for _ in range(count)]

    def read(address, n):
        for base, size, offset, f in maps:
            if base <= address < base + size:
                f.seek(offset + address - base)
                return f.read(n)
        raise KeyError(hex(address))
    main_file = files[CACHE / 'dyld_shared_cache_arm64e']
    main_file.seek(0x1c0)
    at, count = struct.unpack('<II', main_file.read(8))
    main_file.seek(0)
    text = main_file.read()
    for i in range(count):
        address, _, _, path_at, _ = struct.unpack_from('<QQQII', text, at + 32 * i)
        if text[path_at:text.index(b'\0', path_at)].decode() == name:
            header = read(address, 0x8000)
            at = 32
            for _ in range(struct.unpack_from('<I', header, 16)[0]):
                command, size = struct.unpack_from('<II', header, at)
                if command == 0x19 and b'DATA' in header[at + 8:at + 24] or command == 0x19 and b'AUTH' in header[at + 8:at + 24]:
                    base, length = struct.unpack_from('<QQ', header, at + 24)
                    yield read(base, length)
                at += size
            return


def main():
    if not LIBRARY.exists() or not CACHE.exists():
        print('skipped: needs the built library and the shared cache')
        return
    pointers = ours(LIBRARY.read_bytes())
    runs, last = [[]], None
    for at in sorted(pointers):
        diversity, by_address, key = pointers[at]
        if at - 8 != last or not (by_address and key == 0):
            runs.append([])
        if by_address and key == 0:
            runs[-1].append(diversity)
        last = at
    table = max(runs, key=len)
    assert len(table) == 62, len(table)
    best = (0, [])
    for name in ('/usr/lib/libolaf.dylib', '/usr/lib/libfire7.dylib'):
        for data in apples(name):
            values = [(v >> 34 & 0xffff) if v >> 63 else None for v in struct.unpack(f'<{len(data) // 8}Q', data[:len(data) & ~7])]
            for start in range(len(values) - 61):
                if values[start + 2] == table[2] or values[start + 5] == table[5] or values[start + 40] == table[40]:
                    same = [a == b for a, b in zip(values[start:start + 62], table)]
                    if sum(same) > best[0]:
                        best = (sum(same), [i for i, s in enumerate(same) if not s], name)
    print('same signatures:', best[0], 'of 62; different slots:', *best[1:])
    assert best[0] == 62


main()
