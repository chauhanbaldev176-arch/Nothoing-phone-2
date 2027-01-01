#!/usr/bin/env python3
"""Host test of drivers/PongTouch/PongInject.h."""
import subprocess, tempfile
from pathlib import Path
TOUCH = Path(__file__).resolve().parent.parent / 'drivers/PongTouch'
SOURCE = r'''
#include "PongInject.h"
#include <cassert>
#include <initializer_list>
int main() {
  PongInject g; uint32_t x, y; auto ok=[&](const char *s){return pong_inject_parse(s,1080,2412,&g);};
  assert(ok("tap 540 1200") && g.x0==540 && g.y1==1200 && g.ms==80);
  assert(ok("tap 0 2411 500") && g.ms==500);
  assert(ok("swipe 540 2400 540 1000 300") && g.y0==2400 && g.y1==1000 && g.ms==300);
  for(const char *bad:{"","t","tap","tap 1","tap 1080 5","tap 5 2412","tap 1 2 3 4","swipe 1 2 3 4","tap  1 2","tap 1 2 ","tap -1 2","tap 1 99999999999","taps 1 2","swipe 1 2 3 4 5 6","swipe 1 2 3 4 3001","release"})assert(!ok(bad));
  assert(ok("swipe 0 2411 1079 0 100"));
  pong_inject_point(&g,0,9,1080,2412,&x,&y); assert(x==0 && y==65535);
  pong_inject_point(&g,9,9,1080,2412,&x,&y); assert(x==65535 && y==0);
}
'''
with tempfile.TemporaryDirectory() as work:
    cpp, exe = Path(work) / 't.cpp', Path(work) / 't'
    cpp.write_text(SOURCE)
    subprocess.run(['g++', '-std=c++17', '-fsanitize=address,undefined', '-I', str(TOUCH), str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('OK')
