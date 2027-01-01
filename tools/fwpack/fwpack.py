#!/usr/bin/env python3
"""Build pong's RAM firmware pack (PFW1) from read-only phone extracts. Run with python3 -I.

    python3 -I tools/fwpack/fwpack.py build --src work/phone-facts/firmware \
        --listing work/phone-facts/firmware-listing.txt --out build/pong/fwpack.bin \
        [--bt-src work/phone-facts/pull2 --bt-hashes work/phone-facts/pull2.sha256]
    python3 -I tools/fwpack/fwpack.py selftest

Layout (little endian), read by drivers/DitingPower/PongFwPack.h:
    0   "PFW1"   4   u32 count   8   u32 total bytes   12  u32 0
    16  count x { char name[32] (NUL padded), u32 offset, u32 packed, u32 raw, u32 0 }
    then one zlib stream per entry at its offset (zlib's adler32 is checked by inflate).
"""
import argparse, hashlib, io, json, struct, sys, tarfile, tempfile, zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # -I leaves it out
from voicepack import voice_cal

MAGIC, HEADER, ENTRY, NAME = b'PFW1', 16, 48, 32
MAX_RAW = 128 << 20
ADSP_DIR = 'vendor/firmware_mnt/image'
WIFI_DIR = 'vendor/firmware_mnt/image/qca6490'   # modem copy, like diting (not vendor/firmware/qca6490)
WIFI_FIXED = ('amss.bin', 'amss20.bin', 'm3.bin', 'regdb.bin')
# GPU blobs are linked into the kernel by scripts/build-pong-ios27-drivers.py; verified, not packed.
GPU_DIR = 'vendor/firmware'
AMP = 'vendor/firmware/tfa98xx.cnt'
VIDEO = 'vendor/firmware/vpu20_4v.mbn'
# QCA6490 Bluetooth, ROM 2.0 and 2.1; drivers/PongBluetooth picks by the version and board id the chip reports.
BT_DIR = 'vendor/bt_firmware/image'
ACDB = 'vendor/etc/acdbdata/waipio_qrd/QRD_acdb_cal.acdb'
BT_PREFIXES = ('hpbtfw20.tlv', 'hpbtfw21.tlv', 'hpnv20', 'hpnv21')
MODEM = ('modem.mbn', 'ipa_fws.mbn', 'modem_pr.tar')
GPU_FILES = ('gmu_gen70000.bin', 'a730_sqe.fw', 'a730_zap.mdt', 'a730_zap.b01', 'a730_zap.b02')


def read_listing(path):
    out = {}
    for line in Path(path).read_text().splitlines():
        parts = line.split(' ', 2)
        if len(parts) == 3 and parts[0].isdigit() and len(parts[1]) == 64:
            out[parts[2].lstrip('/')] = (int(parts[0]), parts[1])
    return out


def verified(src, rel, listing):
    """Bytes of src/rel, refused unless size and sha256 match the phone listing."""
    if rel not in listing:
        raise SystemExit('refusing: %s is not in the firmware listing' % rel)
    data = (src / rel).read_bytes()
    size, digest = listing[rel]
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        raise SystemExit('refusing: %s does not match the listing (size/sha256)' % rel)
    return data


def collect_bt(src, hashes):
    """The optional Bluetooth entries: [] when a path is not given or not there; a file that differs from its hash
    is refused all the same. hashes: `sha256sum` lines."""
    if not src or not hashes or not Path(hashes).is_file() or not (Path(src) / BT_DIR).is_dir():
        print('note: no Bluetooth firmware packed (--bt-src/--bt-hashes)', file=sys.stderr)
        return []
    listed = dict(reversed(l.split(maxsplit=1)) for l in Path(hashes).read_text().splitlines() if l.strip())
    out = []
    for p in sorted((Path(src) / BT_DIR).iterdir()):
        if not p.is_file() or not p.name.startswith(BT_PREFIXES):
            continue
        data = p.read_bytes()
        if listed.get(BT_DIR + '/' + p.name) != hashlib.sha256(data).hexdigest():
            raise SystemExit('refusing: %s does not match %s' % (p.name, hashes))
        out.append((p.name, data))
    for name in BT_PREFIXES:
        if not any(n.startswith(name) for n, _ in out):
            print('note: no Bluetooth file %s*' % name, file=sys.stderr)
    return out


def collect_voice(src, hashes):
    """The optional voice.cal (sound of calls), made from the ACDB of the second pull."""
    if not src or not hashes or not Path(hashes).is_file() or not (Path(src) / ACDB).is_file():
        print('note: no ACDB, so no voice.cal: calls stay without sound (--bt-src/--bt-hashes)', file=sys.stderr)
        return []
    listed = dict(reversed(l.split(maxsplit=1)) for l in Path(hashes).read_text().splitlines() if l.strip())
    data = (Path(src) / ACDB).read_bytes()
    if listed.get(ACDB) != hashlib.sha256(data).hexdigest():
        raise SystemExit('refusing: %s does not match %s' % (ACDB, hashes))
    return [('voice.cal', voice_cal(data))]


def squash_mdt(mdt, piece):
    """Join NAME.mdt + NAME.bNN into the one ELF the PIL loader reads (segment i at its p_offset).
    piece(i) returns the bytes of NAME.bNN or None when the file does not exist."""
    if mdt[:4] != b'\x7fELF' or mdt[5] != 1 or mdt[4] not in (1, 2):
        raise ValueError('mdt is not a little-endian ELF')
    if mdt[4] == 1:
        phoff, = struct.unpack_from('<I', mdt, 28); esize, count = struct.unpack_from('<HH', mdt, 42)
        phdrs = [struct.unpack_from('<IIIIII', mdt, phoff + i * 32) for i in range(count)]
        segs = [(p[1], p[4], p[0]) for p in phdrs]                 # offset, filesz, type
        flags = [struct.unpack_from('<I', mdt, phoff + i * 32 + 24)[0] for i in range(count)]
    else:
        phoff, = struct.unpack_from('<Q', mdt, 32); esize, count = struct.unpack_from('<HH', mdt, 54)
        segs, flags = [], []
        for i in range(count):
            t, f, off, _, _, fs = struct.unpack_from('<IIQQQQ', mdt, phoff + i * 56)
            segs.append((off, fs, t)); flags.append(f)
    head = segs[0][1]
    if segs[0][0] != 0 or head < phoff + esize * count or head > len(mdt):
        raise ValueError('mdt headers do not cover the program headers')
    hashes = [i for i, f in enumerate(flags) if (f >> 24) & 7 == 2]
    if len(hashes) != 1:
        raise ValueError('mdt needs exactly one hash segment')
    size = max(off + fs for off, fs, _ in segs if fs)
    if size > MAX_RAW:
        raise ValueError('joined image too large')
    out = bytearray(size)
    for i, (off, fs, _) in enumerate(segs):
        data = piece(i)
        if not fs:
            if data:
                raise ValueError('b%02d has bytes but its header says none' % i)
            continue
        if data is None and i == 0:
            data = mdt[:head]
        if data is None or len(data) != fs:
            raise ValueError('b%02d missing or not %d bytes' % (i, fs))
        out[off:off + fs] = data
    if bytes(out[:head]) != mdt[:head]:
        raise ValueError('b00 differs from the mdt headers')
    h = hashes[0]
    if len(mdt) == head + segs[h][1] and mdt[head:] != out[segs[h][0]:segs[h][0] + segs[h][1]]:
        raise ValueError('mdt hash segment differs from b%02d' % h)
    return bytes(out)


def pack(entries):
    """entries: list of (name, raw bytes) -> PFW1 bytes."""
    names = [n for n, _ in entries]
    if len(set(names)) != len(names):
        raise ValueError('duplicate name')
    blobs = [zlib.compress(raw, 9) for _, raw in entries]
    at = HEADER + ENTRY * len(entries)
    table = b''
    for (name, raw), blob in zip(entries, blobs):
        enc = name.encode()
        if not enc or len(enc) >= NAME or b'/' in enc or not raw or len(raw) > MAX_RAW:
            raise ValueError('bad entry ' + name)
        table += struct.pack('<32sIIII', enc, at, len(blob), len(raw), 0)
        at += len(blob)
    return MAGIC + struct.pack('<III', len(entries), at, 0) + table + b''.join(blobs)


def unpack(data):
    """Same checks as PongFwPack.h; returns {name: raw bytes}."""
    if data[:4] != MAGIC:
        raise ValueError('magic')
    count, total, _ = struct.unpack_from('<III', data, 4)
    if total > len(data) or count > 1024 or HEADER + ENTRY * count > total:
        raise ValueError('header')
    out = {}
    for i in range(count):
        name, off, packed, raw, _ = struct.unpack_from('<32sIIII', data, HEADER + ENTRY * i)
        if b'\0' not in name or off > total or not packed or packed > total - off or not raw or raw > MAX_RAW:
            raise ValueError('entry %d' % i)
        body = zlib.decompress(data[off:off + packed])
        if len(body) != raw:
            raise ValueError('size of ' + name.decode())
        out[name.split(b'\0')[0].decode()] = body
    return out


def dsp_image(src, name, listing):
    def piece(i):
        rel = '%s/%s.b%02d' % (ADSP_DIR, name, i)
        return verified(src, rel, listing) if (src / rel).exists() else None
    return squash_mdt(verified(src, '%s/%s.mdt' % (ADSP_DIR, name), listing), piece)


# What the sensor hub reads: its path on the phone <- where a pull has it. soc0's values choose the board's files.
SENSOR_DIRS = (('mnt/vendor/persist/sensors/registry', 'calibration/sensors/registry'),
               ('sys/devices/soc0', 'soc0'), ('vendor/etc/sensors', 'pull2/vendor/etc/sensors'))


def ustar(files):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode='w', format=tarfile.USTAR_FORMAT) as tar:
        for name, data in sorted(files.items()):
            info = tarfile.TarInfo(name); info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    return out.getvalue()


def sensors_tar(facts):
    """The sensor hub's files as a ustar with their phone paths (PongFastRpc.h reads it)."""
    files = {}
    for phone, pulled in SENSOR_DIRS:
        found = {'%s/%s' % (phone, p.relative_to(facts / pulled)): p.read_bytes()
                 for p in (facts / pulled).rglob('*') if p.is_file()}
        if not found:
            raise SystemExit('refusing: %s is missing; the sensor hub needs the phone\'s /%s' % (facts / pulled, phone))
        files.update(found)
    return ustar(files)


def modem_tar(src, listing):
    """The files the modem asks its file service for (PongModemFiles.h): every one the listing has, none missing."""
    names = [n for n in listing if n.startswith(ADSP_DIR + '/modem_pr/')]
    if not names:
        raise SystemExit('refusing: no modem_pr in the firmware listing')
    return ustar({n[len(ADSP_DIR) + 1:]: verified(src, n, listing) for n in names})


def collect(src, listing, facts=None, modem=False):
    src = Path(src)
    adsp = dsp_image(src, 'adsp', listing)
    wifi_dir = src / WIFI_DIR
    names = list(WIFI_FIXED) + sorted(p.name for p in wifi_dir.iterdir()
                                      if p.is_file() and p.name.startswith(('bdwlan.', 'bdwlang.')))
    if not any(n.startswith('bdwlan.') for n in names):
        raise SystemExit('refusing: no bdwlan board data')
    entries = [('adsp.mbn', adsp)] + [(n, verified(src, WIFI_DIR + '/' + n, listing)) for n in names]
    if facts:
        entries += [('slpi.mbn', dsp_image(src, 'slpi', listing)), ('sensors.tar', sensors_tar(facts))]
    if modem:
        entries += [('modem.mbn', dsp_image(src, 'modem', listing)), ('ipa_fws.mbn', dsp_image(src, 'ipa_fws', listing)),
                    ('modem_pr.tar', modem_tar(src, listing))]
    if (src / AMP).is_file():  # the speaker amplifiers' settings (pong_audio=3)
        entries.append(('tfa98xx.cnt', verified(src, AMP, listing)))
    if (src / VIDEO).is_file():  # the video chip (drivers/PongVideo starts only when this is in the pack)
        entries.append(('vpu20_4v.mbn', verified(src, VIDEO, listing)))
    gpu = {n: len(verified(src, GPU_DIR + '/' + n, listing)) for n in GPU_FILES}
    return entries, gpu


def build(a):
    listing = read_listing(a.listing)
    entries, gpu = collect(a.src, listing, a.sensors, a.modem)
    bt = collect_bt(a.bt_src, a.bt_hashes)
    entries += bt + collect_voice(a.bt_src, a.bt_hashes)
    data = pack(entries)
    if unpack(data) != dict(entries):
        raise SystemExit('round trip failed')
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(data)
    groups = {'adsp': [e for e in entries if e[0] == 'adsp.mbn'],
              'sensors': [e for e in entries if e[0] in ('slpi.mbn', 'sensors.tar')],
              'modem': [e for e in entries if e[0] in MODEM],
              'wifi': [e for e in entries if e[0] not in ('adsp.mbn', 'slpi.mbn', 'sensors.tar', 'tfa98xx.cnt', 'vpu20_4v.mbn', 'voice.cal', *MODEM) and e not in bt], 'bluetooth': bt}
    report = {'pack': str(a.out), 'bytes': len(data), 'mib': round(len(data) / 2**20, 2),
              'sha256': hashlib.sha256(data).hexdigest(), 'entries': len(entries),
              'raw': {g: sum(len(r) for _, r in v) for g, v in groups.items()},
              'gpu_verified_not_packed': gpu}
    print(json.dumps(report, indent=2))


def selftest(a):
    # A tiny ELF32 split image: b00 headers, b01 load segment, b02 hash; b03 empty (no file).
    phoff, n = 52, 4
    head = 52 + 32 * n
    ph = [(0, 0, 0, head, 0x07000000), (1, 0x1000, 0x8000, 5, 0x08000005),
          (0, 0x2000, 0, 3, 0x02000000), (1, 0x3000, 0x9000, 0, 0x08000006)]
    elf = bytearray(b'\x7fELF\x01\x01\x01' + bytes(45))
    struct.pack_into('<I', elf, 28, phoff); struct.pack_into('<HH', elf, 42, 32, n)
    for i, (t, off, va, fs, fl) in enumerate(ph):
        elf += struct.pack('<8I', t, off, va, va, fs, fs, fl, 0x1000)
    b = {0: bytes(elf), 1: b'hello', 2: b'HSH'}
    mdt = bytes(elf) + b[2]
    joined = squash_mdt(mdt, b.get)
    assert len(joined) == 0x2003 and joined[0x1000:0x1005] == b'hello' and joined[0x2000:] == b'HSH'
    assert joined[:head] == bytes(elf) and joined[head:0x1000] == bytes(0x1000 - head)
    for bad in ({0: b[0], 2: b[2]}, {0: b[0], 1: b'hell', 2: b[2]}, {0: b[0], 1: b[1], 2: b'XXX'}):
        try:
            squash_mdt(mdt, bad.get); raise AssertionError('accepted a bad split image')
        except ValueError:
            pass
    items = [('adsp.mbn', joined), ('m3.bin', b'm3'), ('bdwlan.e8b', bytes(range(256)) * 100)]
    data = pack(items)
    for bad in ([('x', b'')], [('a/b', b'1')], [('x', b'1'), ('x', b'2')]):
        try:
            pack(bad); raise AssertionError('packed a bad entry')
        except ValueError:
            pass
    if a.sample:
        a.sample.write_bytes(data)   # input for test_pack.c
    assert unpack(data) == dict(items)
    for corrupt in (b'XFW1' + data[4:], data[:-1]):
        try:
            unpack(corrupt); raise AssertionError('accepted a corrupt pack')
        except (ValueError, zlib.error, struct.error):
            pass
    # Listing check refuses a changed byte.
    with tempfile.TemporaryDirectory() as t:
        p = Path(t) / 'vendor/x.bin'; p.parent.mkdir(); p.write_bytes(b'abc')
        lst = {'vendor/x.bin': (3, hashlib.sha256(b'abc').hexdigest())}
        assert verified(Path(t), 'vendor/x.bin', lst) == b'abc'
        p.write_bytes(b'abd')
        try:
            verified(Path(t), 'vendor/x.bin', lst); raise AssertionError('accepted a changed file')
        except SystemExit:
            pass
        name = 'modem_pr/' + 'n' * 95
        q = Path(t) / ADSP_DIR / name; q.parent.mkdir(parents=True); q.write_bytes(b'x')
        lst = {'%s/%s' % (ADSP_DIR, name): (1, hashlib.sha256(b'x').hexdigest())}
        with tarfile.open(fileobj=io.BytesIO(modem_tar(Path(t), lst))) as tar:
            assert tar.getnames() == [name]
        for _, pulled in SENSOR_DIRS:
            q = Path(t) / pulled / 'deep' / ('n' * 90); q.parent.mkdir(parents=True); q.write_bytes(b'x')
        with tarfile.open(fileobj=io.BytesIO(sensors_tar(Path(t)))) as tar:
            assert tar.getnames() == ['%s/deep/%s' % (d, 'n' * 90) for d, _ in SENSOR_DIRS]
        q.unlink()
        try:
            sensors_tar(Path(t)); raise AssertionError('packed sensors without a needed directory')
        except SystemExit:
            pass
    # Bluetooth is optional: no paths, no directory and no patch file all still give a pack; a changed file does not.
    with tempfile.TemporaryDirectory() as t:
        d, sums = Path(t) / BT_DIR, Path(t) / 'sums'
        assert collect_bt(None, None) == [] and collect_voice(t, sums) == [] and collect_bt(t, sums) == []
        d.mkdir(parents=True)
        (d / 'hpnv21.b8c').write_bytes(b'nvm'); (d / 'other.bin').write_bytes(b'no')
        sums.write_text('%s  %s/hpnv21.b8c\n' % (hashlib.sha256(b'nvm').hexdigest(), BT_DIR))
        assert collect_bt(t, sums) == [('hpnv21.b8c', b'nvm')]
        (d / 'hpnv21.b8c').write_bytes(b'nvx')
        try:
            collect_bt(t, sums); raise AssertionError('accepted a changed Bluetooth file')
        except SystemExit:
            pass
    print('selftest: PASS')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    b.add_argument('--src', type=Path, required=True, help='phone-facts/firmware (holds vendor/...)')
    b.add_argument('--listing', type=Path, required=True, help='phone-facts/firmware-listing.txt')
    b.add_argument('--out', type=Path, required=True)
    b.add_argument('--sensors', type=Path, help='phone-facts: also pack the sensor DSP and its files (boot-arg pong_sensors)')
    b.add_argument('--modem', action='store_true', help='also pack modem.mbn (107 MB), ipa_fws.mbn and modem_pr.tar (boot-arg pong_modem)')
    b.add_argument('--bt-src', type=Path, help='optional: phone-facts/pull2 (holds vendor/bt_firmware/image)')
    b.add_argument('--bt-hashes', type=Path, help='optional: phone-facts/pull2.sha256')
    b.set_defaults(func=build)
    t = sub.add_parser('selftest')
    t.add_argument('--sample', type=Path, help='also write the test pack here (for test_pack.c)')
    t.set_defaults(func=selftest)
    a = p.parse_args()
    a.func(a)


if __name__ == '__main__':
    main()
