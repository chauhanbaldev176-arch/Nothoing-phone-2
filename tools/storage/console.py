#!/usr/bin/env python3
"""iOS's USB console from WSL.  console.py log SECONDS OUT | shot OUT.png | send "COMMAND" """
import struct
import subprocess
import sys
import zlib
from pathlib import Path

POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
SHARE, WINDOWS = Path('/mnt/c/Users/Public'), 'C:\\Users\\Public\\'


def png(rows):
    """rows of RGB332 bytes -> PNG"""
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))
    pixel = [bytes(((c >> 5) * 255 // 7, (c >> 2 & 7) * 255 // 7, (c & 3) * 85)) for c in range(256)]
    raw = b''.join(b'\0' + b''.join(pixel[c] for c in row) for row in rows)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', len(rows[0]), len(rows), 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def console(*args, timeout):
    (SHARE / 'pong-console.ps1').write_bytes((Path(__file__).parent / 'console.ps1').read_bytes())
    r = subprocess.run([POWERSHELL, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', WINDOWS + 'pong-console.ps1',
                        '-Out', WINDOWS + 'pong-live.txt', *args], capture_output=True, timeout=timeout, stdin=subprocess.DEVNULL)
    print(r.stdout.decode(errors='replace').replace('\r', '').strip()[-1500:])
    return r.returncode


if __name__ == '__main__':
    if sys.argv[1:2] == ['log'] and len(sys.argv) == 4:
        code = console('-Seconds', sys.argv[2], timeout=int(sys.argv[2]) + 30)
        Path(sys.argv[3]).write_bytes((SHARE / 'pong-live.txt').read_bytes()) if not code else None
    elif sys.argv[1:2] == ['shot'] and len(sys.argv) == 3:
        code = console('-Seconds', '20', '-Shot', WINDOWS + 'pong-shot.txt', timeout=60)
        if not code:
            rows = [bytes.fromhex(line.split()[1]) for line in (SHARE / 'pong-shot.txt').read_text().splitlines()]
            Path(sys.argv[2]).write_bytes(png([r for r in rows if len(r) == len(rows[0])]))
    elif sys.argv[1:2] == ['send'] and len(sys.argv) == 3:
        code = console('-Seconds', '15', '-Send', sys.argv[2], timeout=45)
    else:
        raise SystemExit(__doc__)
    sys.exit(code)
