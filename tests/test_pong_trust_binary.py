#!/usr/bin/env python3
"""--trust-binary: the hash comes from the SHA-256 code directory, and a wrong file is refused."""
import hashlib, importlib.util, struct
from pathlib import Path
path = Path(__file__).resolve().parents[1] / 'scripts/build-pong-ios27-bootimg.py'
spec = importlib.util.spec_from_file_location('bootimg', path)
b = importlib.util.module_from_spec(spec); spec.loader.exec_module(b)

directory = struct.pack('>2I', 0xfade0c02, 64).ljust(37, b'\0') + b'\x02' + bytes(26)
old = struct.pack('>2I', 0xfade0c02, 64).ljust(37, b'\0') + b'\x01' + bytes(26)
blob = struct.pack('>7I', 0xfade0cc0, 156, 2, 0, 28, 0x1000, 92) + old + directory
macho = struct.pack('<8I', 0xfeedfacf, 0x0100000c, 2, 6, 1, 16, 0, 0) + struct.pack('<4I', 0x1d, 16, 48, len(blob)) + blob
want = hashlib.sha256(directory).digest()[:20]
assert b.cdhash(macho) == want
for bad in (macho[:16] + bytes(4) + macho[20:], b'\xca\xfe\xba\xbe' + macho[4:], macho[:48 + 92 + 37] + b'\x01' + macho[48 + 92 + 38:]):
    try:
        b.cdhash(bad)
    except ValueError:
        continue
    raise AssertionError('accepted a bad file')


class File:
    def read_bytes(self):
        return macho


module = b.trust_caches([], [File()])
assert module[:8] == struct.pack('<2I', 1, 8) and module[8:12] == struct.pack('<I', 2)
assert module[28:32] == struct.pack('<I', 1) and module[32:] == want + bytes([2, 0, 0, 0])
print('OK')
