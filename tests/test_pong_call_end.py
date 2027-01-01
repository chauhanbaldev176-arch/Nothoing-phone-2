#!/usr/bin/env python3
"""A call the other side hung up (modem reason 390) reaches iOS as an ordinary end (145); every other reason is untouched."""
import subprocess
import tempfile
from pathlib import Path

D = Path(__file__).resolve().parents[1] / 'drivers/PongModem/sdx70/commcenter'
use = (D / 'MarbleVoiceBindings.inc').read_text()
assert use.index('mvNoteHost(sub,sdu') < use.index('cbd_find(sdu, size, 0x14') < use.index('mvFormatEnd(sdu')   # only the copy iOS gets, after our own reading
CODE = '''#include <cassert>
#include <cstdint>
#include <cstring>
static uint32_t native_xigua_call_ui[16];
#include "%s"
static void is(uint8_t *in, unsigned n, const uint8_t *want) { mvFormatEnd(in, n); assert(!memcmp(in, want, n)); }
int main() {
    uint8_t a[] = {1, 1, 0x86, 1}, A[] = {1, 1, 145, 0}; is(a, 4, A);
    uint8_t b[] = {2, 1, 29, 0, 2, 0x86, 1}, B[] = {2, 1, 29, 0, 2, 145, 0}; is(b, 7, B);
    uint8_t c[] = {1, 1, 0x68, 1}, C[] = {1, 1, 0x68, 1}; is(c, 4, C);          // 360, never answered
    uint8_t d[] = {2, 1, 0x86, 1}, E[] = {2, 1, 0x86, 1}; is(d, 4, E);          // the count does not fit the length
    mvFormatEnd(nullptr, 0); mvFormatCalls(d, 0);
}
''' % (D / 'MarbleVoiceFormatter.inc')
with tempfile.TemporaryDirectory() as t:
    (Path(t) / 'a.cpp').write_text(CODE.replace('mvFormatCalls(d, 0);', 'uint8_t none[] = {0}; mvFormatCalls(none, 0);'))
    subprocess.run(['clang++', '-std=c++17', '-Wall', '-Werror', '-fsanitize=address,undefined', t + '/a.cpp', '-o', t + '/a'], check=True)
    subprocess.run([t + '/a'], check=True)
print('call end: ok')
