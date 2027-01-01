#!/usr/bin/env python3
"""Puts iOS into pinned files inside Android's userdata over adb (root), and takes it out again.

  install.py check     read only: is this phone and its storage what we expect, is there room
  install.py reserve   creates /data/pong-ios (ordinary Android files), then does prove
  install.py prove     proves where the files' blocks are by writing random data into the files (not after write)
  install.py write     copies iOS into those blocks only, through a dm-linear device, in pieces that are each read back;
                       run it again after an interruption and it goes on where it stopped
  install.py data      writes only the empty Data disk again: erases everything iOS has saved
  install.py verify    read only: the files still are where the boot image will look (run before every iOS start)
  install.py boot IMG  puts a boot image (pong-ios27-storage.img) where the boot menu (tools/menu) finds it: a fifth pinned file, made the first
                       time, then only written again. Leaves the menu's map of it in the work folder. Starts and flashes nothing
  install.py remove    deletes /data/pong-ios
"""
import hashlib
import json
import os
import secrets
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / 'menu')]
import build as menu  # noqa: E402
import pongmap  # noqa: E402

ADB = os.environ.get('PONG_ADB', '/mnt/c/platform-tools/adb.exe')
# Another Android may be plugged in too, and this writes to storage: only the phone in pong.serial (work/pong-only.sh), else none.
SERIAL = Path.home() / 'hakios/work/pong.serial'
os.environ['ANDROID_SERIAL'] = (SERIAL.read_text().strip() if SERIAL.exists() else '') or 'pong-not-connected'
os.environ['WSLENV'] = 'ANDROID_SERIAL:' + os.environ.get('WSLENV', '')
WORK = Path.home() / 'hakios/build/storage'
IPSW = Path.home() / 'hakios/ipsw/24B156/os'
IMAGES = {'os': IPSW / '141-10103-223.dmg', 'systemos': IPSW / '141-10617-235.dmg', 'data': WORK / 'data.img'}
DIR, PIN = '/data/pong-ios', '/data/pong-ios/pongpin'
FIRST, LAST = 1913416, 60884986         # pong's userdata (sda13) in 4 KiB LBAs, measured 2026-12-24
PIECE = 128 << 20
BOOT_BYTES = 240 << 20                  # the boot file: a boot image and room for it to grow
SPARE = 20 << 30                        # left free for Android


def again(action):
    """Repeats an action that may safely run twice when the USB link drops; waits up to 5 minutes for the phone each time."""
    for left in range(5, -1, -1):
        try:
            return action()
        except (SystemExit, subprocess.SubprocessError) as error:
            present = subprocess.run([ADB, 'get-state'], capture_output=True).stdout.strip() == b'device'
            if not left or (present and 'STOP' in str(error)):
                raise
            print('  trying again:', str(error).splitlines()[-1][:120], flush=True)
            try:
                subprocess.run([ADB, 'wait-for-device'], timeout=300, capture_output=True)
            except subprocess.TimeoutExpired:
                raise SystemExit('STOP: the phone has been away for 5 minutes; reconnect it and run this step again')
            time.sleep(3)


def root(script, timeout=120):
    """Runs a shell script as root on the phone; its output, or an exception."""
    quoted = "'" + script.replace("'", "'\\''") + "'"
    r = subprocess.run([ADB, 'shell', '-T', 'su -c ' + quoted], stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
    if r.returncode:
        raise SystemExit(f'phone: failed ({r.returncode}): {script[:120]}\n{(r.stderr or r.stdout).decode(errors="replace")[-600:]}')
    return r.stdout.decode(errors='replace').replace('\r', '')


def send(data, script, timeout=120):
    """Runs a root script on the phone with these bytes as its input; returns its one line of output.

    Not through adb's own stdin: adb.exe ends that at the first 0x1a byte. The data goes over an adb reverse port.
    """
    done, size = threading.Event(), len(data)
    with socket.create_server(('127.0.0.1', 0)) as server:
        port = server.getsockname()[1]
        server.settimeout(60)

        def serve():
            try:
                connection, _ = server.accept()
                with connection:
                    connection.sendall(data)
                    done.wait(timeout)                      # closing early could cut off what adb still holds
            except OSError:
                pass                                        # the phone's side then fails or hashes differently
        threading.Thread(target=serve, daemon=True).start()
        subprocess.run([ADB, 'reverse', f'tcp:{port}', f'tcp:{port}'], check=True, capture_output=True)
        # Its stdin stays open: nc quits when that ends.
        phone = subprocess.Popen([ADB, 'shell', '-T', f"su -c 'nc 127.0.0.1 {port} | head -c {size} | ({script}; echo rc=$?)'"],
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        killer = threading.Timer(timeout, phone.kill)
        killer.start()
        try:
            lines = []
            for line in phone.stdout:
                lines.append(line.decode(errors='replace').strip())
                if lines[-1].startswith('rc='):
                    break
        finally:
            done.set()
            phone.stdin.close()
            phone.wait()
            killer.cancel()
            subprocess.run([ADB, 'reverse', '--remove', f'tcp:{port}'], capture_output=True)
    if not lines or lines[-1] != 'rc=0':
        raise SystemExit(f'phone: sending failed: {lines[-3:]}')
    return lines[0]


def table(found, device):
    """dmctl's linear targets (512-byte sectors) that join a file's pieces into one block device."""
    at, words = 0, []
    for physical, blocks in found:
        words += ['linear', str(at * 8), str(blocks * 8), device, str(physical * 8)]
        at += blocks
    return ' '.join(words)


def samples(found):
    """(block in the file, block on userdata) of the first and last block of every piece."""
    at, out = 0, []
    for physical, blocks in found:
        out += [(at, physical)] + ([(at + blocks - 1, physical + blocks - 1)] if blocks > 1 else [])
        at += blocks
    return out


def check(fresh=True):
    facts = root(f'''U=$(readlink -f /dev/block/by-name/userdata); B=$(basename $U)
echo part $B $(cat /sys/class/block/$B/start) $(cat /sys/class/block/$B/size) $(cat /sys/class/block/$B/dev)
echo table $(dmctl table userdata | tail -1 | tr -d , | sed -E "s/[0-9a-fA-F]{{32,}}/KEY/g")
D=$(basename $(readlink -f $(grep -E " /data f2fs " /proc/mounts | head -1 | cut -d" " -f1)))
echo pin $(grep -c pin_file /sys/fs/f2fs/$D/features)
echo free $(stat -f -c "%a %S" /data)
echo board $(tr -d "\\0" < /proc/device-tree/model)
echo battery $(cat /sys/class/power_supply/battery/capacity)
[ -e {DIR} ] && echo exists yes || echo exists no''')
    f = {line.split()[0]: line.split()[1:] for line in facts.splitlines() if line.split()}
    free = int(f['free'][0]) * int(f['free'][1])           # here, because the phone's shell counts in 32 bits
    need = sum(p.stat().st_size for p in IMAGES.values())
    problems = []
    if f['part'][:3] != ['sda13', str(FIRST * 8), str((LAST - FIRST + 1) * 8)]:
        problems.append(f'userdata is not where it was measured: {f["part"]}')
    t = f['table']          # "0-N: default-key CIPHER KEY IV major:minor START options": START 0 makes file system block N userdata block N
    if 'default-key' not in t or f['part'][3] not in t or t[t.index(f['part'][3]) + 1] != '0':
        problems.append('userdata is not mapped straight onto its partition')
    if f['pin'] != ['1']:
        problems.append('the file system cannot pin files')
    if int(f['battery'][0]) < 40:
        problems.append(f'battery at {f["battery"][0]} %, needs 40')
    if fresh and f['exists'] != ['no']:
        problems.append(f'{DIR} already exists')
    if fresh and free < need + SPARE:
        problems.append(f'only {free >> 30} GiB free, needs {(need + SPARE) >> 30}')
    print('board:', ' '.join(f['board']), '| free GiB:', free >> 30, '| iOS GiB:', round(need / 2**30, 1), '| battery:', f['battery'][0])
    if problems:
        raise SystemExit('STOP: ' + '; '.join(problems))
    return f['part'][3]


def read_maps():
    maps = {}
    for name in (*IMAGES, 'stamp'):
        size, found = pongmap.pieces(root(f'{PIN} map {DIR}/{name}'), name)
        if size != (4096 if name == 'stamp' else IMAGES[name].stat().st_size):
            raise SystemExit(f'STOP: {name} has the wrong size')
        maps[name] = (size, found)
    return maps


def build_map(maps, ident):
    return pongmap.storage_map(FIRST, LAST, ident, [maps[n] for n in IMAGES], maps['stamp'])


def raw_hashes(blocks):
    """Hash of userdata's own blocks as they are on the medium."""
    lines = '\n'.join(f'dd if=/dev/block/sda13 bs=4096 skip={b} count=1 2>/dev/null | sha256sum' for b in blocks)
    return [line.split()[0] for line in root('sync; blockdev --flushbufs /dev/block/sda13; echo 3 > /proc/sys/vm/drop_caches\n' + lines).splitlines()]


def reserve():
    check()
    tool = (WORK / 'pongpin').read_bytes()
    root(f'mkdir -m 700 {DIR}')
    send(tool, f'cat > {PIN} && chmod 700 {PIN}')
    if root(f'sha256sum {PIN}').split()[0] != hashlib.sha256(tool).hexdigest():
        raise SystemExit('STOP: the tool did not arrive intact')
    for name in (*IMAGES, 'stamp'):
        size = 4096 if name == 'stamp' else IMAGES[name].stat().st_size
        root(f'{PIN} make {DIR}/{name} {size} > /dev/null', timeout=1800)
    prove()


def prove_place(name, found):
    """Writing the file the ordinary way must change exactly these blocks of userdata."""
    spots = samples(found)
    for start in range(0, len(spots), 64):
        part = spots[start:start + 64]
        before = again(lambda: raw_hashes([b for _, b in part]))
        again(lambda: root('\n'.join(f'dd if=/dev/urandom of={DIR}/{name} bs=4096 seek={a} count=1 conv=notrunc,fsync 2>/dev/null' for a, _ in part)))
        after = again(lambda: raw_hashes([b for _, b in part]))
        if len(before) != len(part) or len(after) != len(part) or any(x == y for x, y in zip(before, after)):
            raise SystemExit(f'STOP: {name} is not where the file system says; nothing was written directly')


def prove():
    if (WORK / 'install.json').exists():
        raise SystemExit('STOP: iOS may already be in these files; prove would damage it')
    again(lambda: check(fresh=False))
    maps = again(read_maps)
    ident = secrets.token_bytes(16)
    blob = build_map(maps, ident)
    for name, (_, found) in maps.items():
        prove_place(name, found)
    if again(read_maps) != maps:
        raise SystemExit('STOP: the files moved')
    (WORK / 'pong.map').write_bytes(blob)
    (WORK / 'install.json').write_text(json.dumps({'id': ident.hex(), 'done': {}, 'written': False}))
    print('proven:', {n: len(found) for n, (_, found) in maps.items()}, 'pieces')


def verify(need_written=True):
    state = json.loads((WORK / 'install.json').read_text())
    check(fresh=False)
    maps = read_maps()
    if build_map(maps, bytes.fromhex(state['id'])) != (WORK / 'pong.map').read_bytes():
        raise SystemExit('STOP: the files are not where they were. Do not start iOS.')
    if need_written:
        want = hashlib.sha256(pongmap.stamp_block(bytes.fromhex(state['id']))).hexdigest()
        if not state['written'] or raw_hashes([maps['stamp'][1][0][0]]) != [want]:
            raise SystemExit('STOP: iOS is not completely installed')
    print('the files are in place')
    return state, maps


def write():
    state, maps = again(lambda: verify(need_written=False))
    (WORK / 'stamp.img').write_bytes(pongmap.stamp_block(bytes.fromhex(state['id'])))
    for name in (*IMAGES, 'stamp'):                         # the stamp last: iOS refuses to start without it
        image, node = IMAGES.get(name, WORK / 'stamp.img'), f'pong-ios-{name}'
        size, started = image.stat().st_size, time.time()
        # Looked up by name inside every command: after a restart of the phone the same dm number can be another partition.
        find = f'P=$(dmctl getpath {node} </dev/null) && [ -b "$P" ] && [ "$(blockdev --getsize64 $P)" = {size} ]'
        # $D, not the path: Windows allows 32767 characters and a file can have several hundred pieces.
        make = f'D=/dev/block/sda13; dmctl delete {node} >/dev/null 2>&1; dmctl create {node} {table(maps[name][1], "$D")} >/dev/null && {find}'
        if len(make) > 32000:
            raise SystemExit(f'STOP: {name} is in too many pieces for one command')
        again(lambda: root(make))
        with open(image, 'rb') as f:
            f.seek(state['done'].get(name, 0))
            while data := f.read(PIECE):
                at = state['done'].get(name, 0)
                where, blocks = f'bs=4096 seek={at // 4096}', len(data) // 4096

                def copy():
                    if subprocess.run([ADB, 'get-state'], capture_output=True).stdout.strip() != b'device':
                        raise SystemExit('the phone is not connected')
                    try:
                        root(find)
                    except SystemExit:                      # the phone restarted: look at the files again before using them
                        verify(need_written=False)
                        root(make)
                    if data.count(0) == len(data):
                        root(f'{find} && dd if=/dev/zero of=$P {where} count={blocks} conv=notrunc,nocreat,fsync 2>/dev/null')
                    else:
                        send(data, f'{find} && dd of=$P {where} conv=notrunc,nocreat,fsync 2>/dev/null')
                    got = root(f'{find} && blockdev --flushbufs $P && echo 3 > /proc/sys/vm/drop_caches && '
                               f'dd if=$P bs=4096 skip={at // 4096} count={blocks} 2>/dev/null | sha256sum')
                    if got.split()[0] != hashlib.sha256(data).hexdigest():
                        raise SystemExit(f'{name} read back differently at byte {at}')
                again(copy)
                state['done'][name] = at + len(data)
                (WORK / 'install.json').write_text(json.dumps(state))
                if (at // PIECE) % 8 == 7:
                    print(f'  {name}: {(at + len(data)) * 100 // size} %, {time.time() - started:.0f} s', flush=True)
        again(lambda: root(f'sync; dmctl delete {node}'))
        print(f'{name}: {size >> 20} MiB written and read back the same, {time.time() - started:.0f} s', flush=True)
    state['written'] = True
    (WORK / 'install.json').write_text(json.dumps(state))
    again(verify)


def data():
    state, _ = again(lambda: verify(need_written=False))
    state['written'] = False
    state['done'].pop('data', None)
    (WORK / 'install.json').write_text(json.dumps(state))
    write()


def boot(image):
    again(lambda: verify())
    pieces = WORK / 'boot.pieces'
    if root(f'[ -e {DIR}/boot ] && echo yes || echo no').strip() == 'no':
        root(f'{PIN} make {DIR}/boot {BOOT_BYTES} > /dev/null', timeout=600)
        pieces.unlink(missing_ok=True)
    size, found = pongmap.pieces(again(lambda: root(f'{PIN} map {DIR}/boot')), 'boot')
    if size != BOOT_BYTES:
        raise SystemExit('STOP: the boot file has the wrong size')
    now = '\n'.join(f'{FIRST + physical} {blocks}' for physical, blocks in found)
    if pieces.exists():                                     # the menu on the phone holds this list: it must stay true
        ident, _, old = pieces.read_text().partition('\n')
        if old != now:
            raise SystemExit('STOP: the boot file is not where it was; the menu needs to be made again')
    else:
        prove_place('boot', found)
        ident = secrets.token_hex(16)
        pieces.write_text(ident + '\n' + now)
    data = menu.boot_file(Path(image).read_bytes(), bytes.fromhex(ident))
    if len(data) > size:
        raise SystemExit('STOP: this image is bigger than the boot file')
    node = 'pong-ios-boot'
    find = f'P=$(dmctl getpath {node} </dev/null) && [ -b "$P" ] && [ "$(blockdev --getsize64 $P)" = {size} ]'
    again(lambda: root(f'D=/dev/block/sda13; dmctl delete {node} >/dev/null 2>&1; dmctl create {node} {table(found, "$D")} >/dev/null && {find}'))
    # Without its first block the file is no boot file: that one goes first of all and comes back last.
    for at, part in [(0, bytes(4096)), *((at, data[at:at + PIECE]) for at in range(4096, len(data), PIECE)), (0, data[:4096])]:
        def copy():
            send(part, f'{find} && dd of=$P bs=4096 seek={at // 4096} conv=notrunc,nocreat,fsync 2>/dev/null')
            got = root(f'{find} && blockdev --flushbufs $P && echo 3 > /proc/sys/vm/drop_caches && '
                       f'dd if=$P bs=4096 skip={at // 4096} count={len(part) // 4096} 2>/dev/null | sha256sum')
            if got.split()[0] != hashlib.sha256(part).hexdigest():
                raise SystemExit(f'boot read back differently at byte {at}')
        copy()                                              # no second try after a restart: the device's number may be another partition's then
    root(f'sync; dmctl delete {node}')
    print(f'boot: {len(data) >> 20} MiB written and read back the same, {len(found)} pieces')


def remove():
    # Deleting does not erase blocks: without this an old boot image would still find its stamp and use blocks Android has taken back.
    root(f'[ ! -e {DIR}/stamp ] || dd if=/dev/zero of={DIR}/stamp bs=4096 count=1 conv=notrunc,fsync 2>/dev/null')
    root(f'for n in os systemos data stamp boot; do dmctl delete pong-ios-$n >/dev/null 2>&1; rm -f {DIR}/$n; done; rm -f {PIN}; rmdir {DIR}')
    (WORK / 'install.json').unlink(missing_ok=True)
    (WORK / 'boot.pieces').unlink(missing_ok=True)
    print('removed')


if __name__ == '__main__':
    actions = {'check': check, 'reserve': reserve, 'prove': prove, 'write': write, 'data': data, 'verify': verify, 'remove': remove}
    if len(sys.argv) == 3 and sys.argv[1] == 'boot':
        boot(sys.argv[2])
        sys.exit()
    if len(sys.argv) != 2 or sys.argv[1] not in actions:
        raise SystemExit(__doc__)
    actions[sys.argv[1]]()
