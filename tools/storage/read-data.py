#!/usr/bin/env python3
"""Reads files iOS has saved, while the phone runs Android. Never writes to the phone, and reads only blocks of our own Data file.

  read-data.py APFSPY RUN info | ls PATH | tree PATH | cat PATH
  APFSPY: UniXNU's tools/apfs/apfs.py. RUN names the cache of what was read; take a new name after every iOS start.
"""
import contextlib
import importlib.util
import subprocess
import sys

import install

PIECE = 64                      # blocks fetched at a time
GPT_START = 0


class PhoneImage:
    def __init__(self, found, size, cache):
        self.found, self.size, self.cache = found, size, cache
        cache.mkdir(parents=True, exist_ok=True)

    def piece(self, number):
        path = self.cache / str(number)
        if path.exists():
            return path.read_bytes()
        first, script = number * PIECE, []
        want = min(PIECE, self.size // 4096 - first)
        for skip, count in ranges(self.found, first, want):
            script.append(f'dd if=/dev/block/sda13 bs=4096 skip={skip} count={count} 2>/dev/null')
        r = subprocess.run([install.ADB, 'exec-out', "su -c '" + '; '.join(script) + "'"], stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        if len(r.stdout) != want * 4096:
            raise SystemExit(f'STOP: short read of piece {number}: {len(r.stdout)}')
        path.write_bytes(r.stdout)
        return r.stdout

    def read(self, off, length):
        off += GPT_START
        length = max(0, min(length, self.size - off))
        size, out = PIECE * 4096, b''
        while len(out) < length:
            at = off + len(out)
            out += self.piece(at // size)[at % size:][:length - len(out)]
        return out

    def close(self):
        pass


def ranges(found, first, count):
    """(block on userdata, blocks) that hold count blocks of the file from its block first."""
    at = 0
    for physical, blocks in found:
        low, high = max(at, first), min(at + blocks, first + count)
        if low < high:
            yield physical + low - at, high - low
        at += blocks


if __name__ == '__main__':
    assert list(ranges([(100, 10), (50, 5), (7, 9)], 8, 10)) == [(108, 2), (50, 5), (7, 3)]
    apfspy, run, command, *path = sys.argv[1:]
    spec = importlib.util.spec_from_file_location('apfs', apfspy)
    apfs = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(apfs)
    with contextlib.redirect_stdout(sys.stderr):
        _, maps = install.verify()
    size, found = maps['data']
    image = PhoneImage(found, size, install.WORK / 'read-data' / run)
    # GPT entry 1 at LBA 2 (512-byte sectors): its first LBA
    GPT_START = int.from_bytes(image.read(2 * 512 + 32, 8), 'little') * 512
    apfs.open_image = lambda _: image
    commands = {'info': apfs.cmd_info, 'ls': apfs.cmd_ls, 'tree': apfs.cmd_tree, 'cat': apfs.cmd_cat}
    commands[command](*(['data'] + path + [None]))
