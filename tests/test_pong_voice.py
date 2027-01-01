#!/usr/bin/env python3
"""Sound of calls: off unless both boot options ask for it, no sound before the DSP confirms the level limit, and voice.cal
carries the phone's calibration unchanged except for that limit."""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DEVICE / 'tools/fwpack'))
import voicepack as V  # noqa: E402

driver = (DEVICE / 'drivers/PongAudio/PongAudio27.cpp').read_text()
sound = (DEVICE / 'drivers/DitingPower/DitingAudio.cpp').read_text()
assert '|| voice != 1) return;' in driver and 'if (mode == 7) enableCalls();' in driver
run = sound[sound.index('bool voiceRun('):sound.index('bool voiceService(')]
assert run.index('PONG_VOICE_OP_REGISTER') < run.index('pong_voice_limit(w,voiceTargetGain(false))') < run.index('"level limit read back",voiceLimited(PONG_VOICE_GAIN)') < run.index('amp(0,true)')
assert run.count('amp(0,true)') == 1 and run.count('amp(1,true)') == 1 and 'voiceTargetGain(want)' in run and 'amps(true)' not in run and 'mic.unmute()' in run
# the loudspeaker: off at the start of every call, only inside the confirmed call, off again before the graphs close
assert run.index('__atomic_store_n(&voiceLoud,0') < run.index('"level limit read back"') < run.index('amp(1,true)&&voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,g))') < run.index('if(loud)clean=amp(1,false)') < run.index('AR_OP_GRAPH_STOP')
assert '!checkedField(a,0x2643,1)||!checkedField(a,0x2603,0)' in sound[sound.index('bool setupAmps('):sound.index('bool amp(')]  # it plays the call's channel, its second input the other one
loud = sound[sound.index('bool pong_voice_loud('):]
assert 'if(!__atomic_load_n(&inCall' in loud[:loud.index('\n}')] and 'amp(' not in loud[:loud.index('\n}')]
assert run.index('now.granted') < run.index('micHardware()')            # a ringing tone never opens the microphone
# iOS's mute: only stored by the hook, switched by the call's thread, and never carried into another call
assert 'if(call.id!=voiceMuteCall)' in run and run.index('mic.unmute()') < run.index('open&&mic.unmute()') and 'mic.' not in sound[sound.index('void voiceMuteSet('):].split('\n')[0]
stream = (DEVICE / 'drivers/DitingPower/DitingIOAudio2.h').read_text()
assert "if(!companion && (enabled || (changed && kind==Receiver)))pong_voice_loud((kind==Speaker)==enabled);" in stream  # the Speaker button (calls-87)
hand = sound[sound.index('bool pong_voice_hand('):]
assert 'seconds>120)return false;' in hand[:hand.index('\n}')] and 'voiceRun' not in hand[:hand.index('\n}')]  # by hand: the same path, for a limited time
request = sound[sound.index('void pong_voice_request('):]
assert not re.search(r'voiceActive|command\(|IOSleep', request[:request.index('\n}')])      # the modem's thread only stores and wakes


def params(b):
    at = 0
    while at < len(b):
        iid, pid, size, _ = struct.unpack_from('<4I', b, at)
        yield iid, pid, b[at + 16:at + 16 + size]
        at += 16 + size + -size % 8
    assert at == len(b)


def listed(part, at):
    n, = struct.unpack_from('<I', part, at)
    return struct.unpack_from('<%dI' % n, part, at + 4)


def decode(payload, sg):
    """what the DSP finds in one voice calibration: [(keys, values, [(instance, parameter, data)])]"""
    one, s, size, _, _, _, tables = struct.unpack_from('<7I', payload)
    assert (one, s) == (1, sg)
    parts, at = [], 12 + size
    for _ in range(4):
        n, = struct.unpack_from('<I', payload, at)
        parts.append(payload[at + 4:at + 4 + n])
        at += 4 + n
    assert at == len(payload)
    _, names, values, pool = parts
    out, p = [], 28
    for _ in range(tables):
        size, keys, _, rows = struct.unpack_from('<4I', payload, p)
        end = p + 4 + size
        p += 16
        for _ in range(rows):
            vals, n = struct.unpack_from('<2I', payload, p)
            row = [next(params(pool[o:o + 16 + (struct.unpack_from('<I', pool, o + 8)[0] + 7) // 8 * 8]))
                   for o, _ in struct.iter_unpack('<2I', payload[p + 8:p + 8 + 8 * n])]
            out.append((listed(names, keys), listed(values, vals), row))
            p += 8 + 8 * n
        assert p == end
    return out


FACTS = Path.home() / 'hakios/work/phone-facts/pull2/vendor/etc/acdbdata/waipio_qrd/QRD_acdb_cal.acdb'
with tempfile.TemporaryDirectory() as tmp:
    exe, args = Path(tmp) / 'voice', []
    if FACTS.is_file():
        acdb = FACTS.read_bytes()
        cal = V.voice_cal(acdb)
        count, size = struct.unpack_from('<2I', cal, 8)
        blobs = [cal[o:o + n] for o, n in struct.iter_unpack('<2I', cal[16:16 + 8 * count])]
        assert size == len(cal) and all(list(params(b)) for b in blobs)
        device = {(i, p): d for i, p, d in params(blobs[2])}
        assert device[0x4287, 0x08001019] == struct.pack('<2I2H', 0, 2, 2, 1)       # tertiary MI2S, SD1: the amplifiers' port
        assert device[0x4287, 0x08001017] == struct.pack('<I2HI', 48000, 32, 2, 1)
        assert device[0x43AF, 0x08001017] == struct.pack('<I2HI', 48000, 16, 1, 1)
        a, gains = V.Acdb(acdb), 0
        for sg, blob in zip(V.VOICE, blobs[5:]):
            (_, _, payload), = params(blob)
            rows = decode(payload, sg)
            source = [(k, v, r) for k, t in a.voice_tables(sg)[2] for v, r in t if k]
            assert [(k, v, [(i, p, V.LIMIT.get((i, p), d)) for i, p, d in r]) for k, v, r in source] == [r for r in rows if r[0]]
            for _, _, r in rows:
                for i, p, d in r:
                    if (i, p) in V.LIMIT:
                        assert d == V.LIMIT[i, p]
                        gains += 1
        assert gains and V.LIMIT[V.GAIN, V.PID_GAIN] == struct.pack('<2H', 0x0B5A, 0)
        (Path(tmp) / 'voice.cal').write_bytes(cal)
        args = [Path(tmp) / 'voice.cal']
        image = FACTS.parents[5] / 'firmware/vendor/firmware_mnt/image/adsp.b18'
        if image.is_file():                 # every module of the call is built into the DSP's image
            dsp = image.read_bytes()
            for b in blobs[:2]:
                for _, pid, d in params(b):
                    if pid == 0x08001002:
                        lists, at = struct.unpack_from('<I', d)[0], 4
                        for _ in range(lists):
                            n, = struct.unpack_from('<I', d, at + 8)
                            for module, _ in struct.iter_unpack('<2I', d[at + 12:at + 12 + 8 * n]):
                                assert struct.pack('<I', module) in dsp, hex(module)
                            at += 12 + 8 * n
    subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-o', exe, DEVICE / 'tests/test_pong_voice.c',
                    DEVICE / 'drivers/DitingPower/DitingAudioReach.c', DEVICE / 'drivers/DitingPower/DitingGpr.c'], check=True)
    subprocess.run([exe], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([exe, *args], check=True, stdout=subprocess.DEVNULL)
print('OK')
