#!/usr/bin/env python3
"""The sound device: its volume table, that it is off by default, that the real speaker only runs limited, and that its board values are pong's."""
import math
import re
import subprocess
import tempfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
adapter = (DEVICE / 'drivers/DitingPower/DitingIOAudio2.h').read_text()
driver = (DEVICE / 'drivers/PongAudio/PongAudio27.cpp').read_text()
build = (DEVICE / 'scripts/build-pong-ios27-drivers.py').read_text()


def table(name):
    return [int(v) for v in re.findall(r'-?\d+', re.search(name + r'\[\]=\{(.*?)\}', adapter)[1].replace('LL', ''))]


gain, db = table('Audio2Gain'), table('Audio2Db')
assert len(gain) == len(db) == 17 and gain[0] == 0 and gain[-1] == 65536 and db[-1] == 0
assert db == sorted(set(db)) and gain == sorted(set(gain))
for g, d in zip(gain[1:], db[1:]):      # what iOS is told (32.32 fixed-point dB) is what the samples get
    assert abs(20 * math.log10(g / 65536) - d / 2**32) < 0.05, (g, d)  # far below what can be heard

speaker = (DEVICE / 'drivers/DitingPower/DitingAudio.cpp').read_text()
assert "'drivers/PongAudio/PongAudio27.cpp'" in build and "'DitingBacklight.cpp', 'PongAudio27.cpp'" in build     # built, classes registered late
assert "'DitingAudio.cpp'" in build and "'DitingAudioReach.c'" in build and "'DitingGpr.c'" in build
# Options 0, 1 and 2 never reach the hardware, and what the DSP gets has passed the limit with the boost converter off.
assert speaker.index('if((mode!=3&&mode!=7)||lock)return') < speaker.index('sheng_adsp_channel("adsp_apps"')
submit = speaker[speaker.index('bool submit('):speaker.index('void completedWrite(const ArAnswer &a){')]
assert submit.index('diting_audio2_fill(') < submit.index('pong_audio_no_bass(') < submit.index('pong_audio_loud_scaled(') < submit.index('ar_write(')
assert speaker.count('ar_write(') == 1 and speaker.count('checkedField(a,PongTfaBoost,0)') == 2
assert 'if(reg>=0xf0)return ' in speaker    # factory (MTP) registers: compared, never written
assert not re.search(r'IODeviceMemory|GeniI2c|DitingAdsp|DitingLowDma', driver)     # touches no hardware
assert driver.index('PE_parse_boot_argn("pong_audio"') < driver.index('OSKextLoadKextWithIdentifier(')
assert 'pong_audio' not in (DEVICE / 'board.toml').read_text()

FACTS = Path.home() / 'hakios/work/phone-facts'
if (FACTS / 'fdt.dts').is_file():
    dts = (FACTS / 'fdt.dts').read_text(errors='replace')
    amps = dict(re.findall(r'tfa98xx@(3[45]) \{[^}]*reset-gpio = <0x\w+ (0x\w+) 0x00>;', dts))
    assert amps == {'34': '0x01', '35': '0x59'} and 'pin(1,1u|(1u<<9),1);pin(89,1u|(1u<<9),1)' in speaker
    ion = re.search(r'qcom,msm-audio-ion \{(.*?)\}', dts, re.S)[1]
    assert 'iommus = <0x53 0x1801 0x00>' in ion and 'addr-pool = <0x10000000 0x10000000>' in ion and 'Stream=0x1801,DmaIova=0x10000000' in speaker
    tert = re.search(r'qcom,msm-dai-q6-mi2s-tert \{(.*?)\}', dts, re.S)[1]
    assert 'dev-id = <0x02>' in tert and 'rx-lines = <0x02>' in tert     # third MI2S port, playback on SD1
    for pin, function in ((121, 'sck'), (122, 'data0'), (123, 'ws'), (124, 'data1')):
        assert re.search(r'pins = "gpio%d";\s*function = "mi2s2_%s"' % (pin, function), dts)
    for pin in (48, 49):
        assert re.search(r'pins = "gpio%d";\s*function = "qup13"' % pin, dts)
    reset = re.findall(r'(wcd938x_reset_\w+) \{.*?pins = "gpio43";.*?config \{(.*?)\}', dts, re.S)
    assert any(n == 'wcd938x_reset_active' and 'output-high' in c for n, c in reset) and 'pin(43,(1u<<9)|(7u<<6),!asserted)' in speaker
container = FACTS / 'firmware/vendor/firmware/tfa98xx.cnt'
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'tfa'
    subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-o', exe, DEVICE / 'tests/test_pong_tfa.c', '-lm'], check=True)
    subprocess.run([exe, *([container] if container.is_file() else [])], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-o', exe, DEVICE / 'tests/test_pong_mic.cpp'], check=True)
    subprocess.run([exe], check=True, stdout=subprocess.DEVNULL)
# The microphone: only in option 7, only between StartIO and StopIO, never ending the speaker, no samples in a log.
mic = speaker[speaker.index('/* ---- the microphone:'):speaker.index('/* ---- a call:')]
assert 'if(mode==7)micService();' in speaker and 'if(on&&(!micWanted||micError))micStop();' in mic
assert 'giveUp(' not in mic and not re.search(r'\b(fail|stop)\(', mic.replace('mic.stop(', ''))
assert mic.index('ok=micVote(i,true)') < mic.index('ok=mic.start()') < mic.index('ok=micGraphStart()') < mic.index('ok=mic.unmute()')
# iOS 27 takes the earpiece and the microphone by these names, port types and controls only (NativeIOA2Audio)
device = (DEVICE / 'drivers/DitingPower/DitingIOAudio2.h').read_text()
assert '{"Speaker","Hawking","HPMic","Receiver","Actuator","Baseband Voice"}' in device and "kind==Receiver?'prec':kind==Actuator?'pact':'pmbi'" in device and "'slct'" in device and "'dsrc'" in device
assert 'if(kind==Microphone)pong_mic_request(true);' in device and device.count('pong_voice_mute(') == 2  # declared, and iOS's own mute only: a route change restarts the input and would unmute the call
assert device.count('pong_mic_request(true)') == 1                       # the silent input never opens the microphone
assert device.count('sheng_audio_request(') - device.count('int sheng_audio_request(') == 2  # both outputs share one switch: audio2output()
print('OK')
