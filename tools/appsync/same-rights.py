"""same-rights.py ORIGINAL COPY : fail unless both programs carry the same name, signing flags and rights (XML and DER)."""
import plistlib
import struct
import sys


def read(path):
    b = open(path, 'rb').read()
    at = 32
    for _ in range(struct.unpack_from('<I', b, 16)[0]):
        command, size = struct.unpack_from('<II', b, at)
        if command == 0x1d:
            s = struct.unpack_from('<I', b, at + 8)[0]
        at += size
    slots = {}
    for i in range(struct.unpack_from('>I', b, s + 8)[0]):
        kind, offset = struct.unpack_from('>II', b, s + 12 + 8 * i)
        slots[kind] = b[s + offset:s + offset + struct.unpack_from('>I', b, s + offset + 4)[0]]
    cd = slots[0]
    name = cd[struct.unpack_from('>I', cd, 20)[0]:].split(b'\0')[0].decode()
    segment = struct.unpack_from('>Q', cd, 80)[0] if struct.unpack_from('>I', cd, 8)[0] >= 0x20400 else None
    return dict(name=name, flags=struct.unpack_from('>I', cd, 12)[0] & ~2, segment=segment, xml=plistlib.loads(slots[5][8:]), der=slots.get(7)), sorted(slots)


(a, sa), (b, sb) = read(sys.argv[1]), read(sys.argv[2])
bad = [k for k in a if a[k] != b[k]]
print(a['name'], 'rights', len(a['xml']), 'and', len(a['der'] or b''), 'DER bytes,', 'DIFFERENT: ' + ', '.join(f'{k} {a[k] if k not in ("xml", "der") else ""} {b[k] if k not in ("xml", "der") else ""}' for k in bad) if bad else 'same in the copy', '| slots', sa, sb)
sys.exit(bool(bad))
