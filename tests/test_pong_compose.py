#!/usr/bin/env python3
"""Host test of drivers/PongCompose.h."""
import subprocess, tempfile
from pathlib import Path
DRIVERS = Path(__file__).resolve().parent.parent / 'drivers'
SOURCE = r'''
#include "PongCompose.h"
#include <cassert>
int main() {
  uint32_t c[16]; auto clear=[&]{for(auto &p:c)p=0xff000000U;};
  uint32_t s[4]={0xff112233U,0x80400000U,0x00000000U,0xffffffffU}; auto b=reinterpret_cast<const uint8_t *>(s);
  clear(); assert(pong_blend_layer(c,4,4,b,16,8,2,2,{0,0,2,2},{1,1,2,2}));
  assert(c[5]==0xff112233U && c[6]==0xff400000U && c[9]==0xff000000U && c[10]==0xffffffffU && c[0]==0xff000000U);
  clear(); assert(pong_blend_layer(c,4,4,b,16,8,2,2,{1,1,1,1},{0,0,4,4})); for(auto p:c)assert(p==0xffffffffU);   // scaled up
  clear(); assert(pong_blend_layer(c,4,4,b,16,8,2,2,{0,0,2,2},{3,3,2,2})); assert(c[15]==0xff112233U);              // clipped
  clear(); assert(pong_blend_layer(c,4,4,b,16,8,2,2,{0,0,2,2},{9,9,2,2})); for(auto p:c)assert(p==0xff000000U);     // off screen
  // the two states backboardd draws on the phone, then ones that need composing
  assert(pong_plain_background(0x80000007U,0xff000000U) && pong_plain_background(1,0));
  assert(!pong_plain_background(0x80000001U,0xff102030U) && !pong_plain_background(1,0xff000000U));
  assert(!pong_blend_layer(c,4,4,b,16,8,2,2,{1,0,2,2},{0,0,2,2}));   // source outside the surface
  assert(!pong_blend_layer(c,4,4,b,12,8,2,2,{0,0,2,2},{0,0,2,2}));   // surface larger than its memory
}
'''
with tempfile.TemporaryDirectory() as work:
    cpp, exe = Path(work) / 't.cpp', Path(work) / 't'
    cpp.write_text(SOURCE)
    compiler = str(Path.home() / 'hakios/build/compiler/build/bin/clang')
    compiler = next((c for c in ('c++', 'g++', 'clang++') if subprocess.run(['which', c], capture_output=True).returncode == 0), compiler)
    subprocess.run([compiler, '-std=c++17', '-fsanitize=address,undefined', '-I', str(DRIVERS), str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('OK')
