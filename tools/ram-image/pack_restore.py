#!/usr/bin/env python3
"""Pack Apple's restore ramdisk (plain APFS) for PongStage's image= option.

Blanks the data blocks of files pong cannot use (the files stay listed), then writes only the blocks that hold data:
  "PONGSPR1", u64 image bytes, u32 CRC-32 of the unpacked image, u32 count, count * (u64 offset, u64 bytes), data
usage: pack_restore.py IMAGE.apfs OUT [--drop PREFIX ...]
"""
import argparse
import struct
import sys
import zlib

DROP = ('usr/standalone/firmware/', 'usr/lib/updaters/', 'usr/sbin/dietappleh', 'usr/libexec/restorecameraispd')
MAGIC = b'PONGSPR1'
ZERO = bytes(4096)


def fletcher_ok(block):
    a = b = 0
    for word in struct.unpack_from('<%dI' % ((len(block) - 8) // 4), block, 8):
        a = (a + word) % 0xffffffff
        b = (b + a) % 0xffffffff
    low = 0xffffffff - (a + b) % 0xffffffff
    high = 0xffffffff - (a + low) % 0xffffffff
    return struct.unpack_from('<Q', block)[0] == high << 32 | low


def leaf_records(block):
    """(key, value) byte pairs of one APFS B-tree leaf with variable-size entries"""
    flags, level, count, table_off, table_len = struct.unpack_from('<HHIHH', block, 32)
    if not flags & 2 or level or flags & 4:
        return
    keys = 56 + table_off + table_len
    end = len(block) - (40 if flags & 1 else 0)
    for i in range(count):
        ko, kl, vo, vl = struct.unpack_from('<4H', block, 56 + table_off + 8 * i)
        yield block[keys + ko:keys + ko + kl], block[end - vo:end - vo + vl] if vo != 0xffff else b''


def read_tree(data):
    if data[32:36] != b'NXSB' or struct.unpack_from('<I', data, 36)[0] != 4096:
        raise SystemExit('not an APFS container with 4096-byte blocks')
    newest = {}    # a rewritten node keeps its object id: take the latest transaction
    for at in range(0, len(data), 4096):
        kind, sub = struct.unpack_from('<2I', data, at + 24)
        if kind & 0xffff in (2, 3) and sub == 0xe:
            block = data[at:at + 4096]
            if fletcher_ok(block):
                oid, xid = struct.unpack_from('<2Q', block, 8)
                if xid >= newest.get(oid, (0,))[0]:
                    newest[oid] = xid, block
    names, stream, extents = {}, {}, {}
    for _, block in newest.values():
        for key, value in leaf_records(block):
            head = struct.unpack_from('<Q', key)[0]
            oid, kind = head & (1 << 60) - 1, head >> 60
            if kind == 9:
                names.setdefault(struct.unpack_from('<Q', value)[0], []).append((oid, key[12:].rstrip(b'\0').decode()))
            elif kind == 3:
                stream.setdefault(oid, set()).add(struct.unpack_from('<Q', value, 8)[0])
            elif kind == 4 and struct.unpack_from('<H', value)[0] & 1:
                stream.setdefault(oid, set()).add(struct.unpack_from('<Q', value, 4)[0])
            elif kind == 8:
                size, block_number = struct.unpack_from('<2Q', value)
                extents.setdefault(oid, []).append((block_number * 4096, size & (1 << 56) - 1))
    return names, stream, extents


def paths(names, oid):
    if oid == 2:
        return ['']
    return [(p + '/' + n).lstrip('/') for parent, n in names.get(oid, []) for p in paths(names, parent)]


def blank(data, drop):
    names, stream, extents = read_tree(data)
    dropped, kept, files = set(), set(), 0
    for oid, streams in stream.items():
        where = paths(names, oid)
        unwanted = bool(where) and all(p.startswith(drop) for p in where)
        files += unwanted
        for s in streams:
            (dropped if unwanted else kept).update(extents.get(s, []))
    ranges = sorted(kept)
    for start, size in sorted(dropped):
        if any(a < start + size and start < a + n for a, n in ranges if a < start + size):   # a clone shares its blocks
            continue
        if size:
            data[start:start + size] = bytes(size)
    return files


def pack(data):
    runs = []
    for at in range(0, len(data), 4096):
        if data[at:at + 4096] != ZERO[:len(data) - at]:
            if runs and sum(runs[-1]) == at:
                runs[-1][1] += min(4096, len(data) - at)
            else:
                runs.append([at, min(4096, len(data) - at)])
    head = MAGIC + struct.pack('<QII', len(data), zlib.crc32(data), len(runs)) + b''.join(struct.pack('<2Q', *r) for r in runs)
    return head + b''.join(bytes(data[a:a + n]) for a, n in runs)


def unpack(packed):
    total, crc, count = struct.unpack_from('<QII', packed, 8)
    out, at = bytearray(total), 24 + 16 * count
    for i in range(count):
        a, n = struct.unpack_from('<2Q', packed, 24 + 16 * i)
        out[a:a + n] = packed[at:at + n]
        at += n
    assert at == len(packed) and zlib.crc32(out) == crc
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('image'); ap.add_argument('out'); ap.add_argument('--drop', nargs='*', default=list(DROP))
    a = ap.parse_args()
    data = bytearray(open(a.image, 'rb').read())
    files = blank(data, tuple(a.drop)) if a.drop else 0
    packed = pack(data)
    if unpack(packed) != data:
        sys.exit('pack self-check failed')
    open(a.out, 'wb').write(packed)
    print(f'{len(data) >> 20} MiB image, {files} files blanked, {len(packed) >> 20} MiB packed')


if __name__ == '__main__':
    main()
