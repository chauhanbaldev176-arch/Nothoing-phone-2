#!/usr/bin/env python3
"""Host test of drivers/NativeUfs/PongExtents.h: iOS may only ever reach its own pieces of userdata."""
import subprocess, sys, tempfile
from pathlib import Path
DRIVERS = Path(__file__).resolve().parent.parent / 'drivers/NativeUfs'
SOURCE = r'''
#include "PongExtents.h"
#include <cassert>
#include <cstdio>
#include <vector>
using Bytes = std::vector<uint8_t>;
static void put(Bytes &b, uint64_t v, int n) {for (int i = 0; i < n; ++i) b.push_back(uint8_t(v >> (8 * i)));}
struct E {uint32_t w; uint64_t lba, n;};
static Bytes make(uint64_t first, uint64_t last, uint64_t stamp, std::vector<E> es) {
  Bytes b; for (char c : {'P','O','N','G','M','A','P','1'}) b.push_back(uint8_t(c));
  for (int i = 0; i < 16; ++i) b.push_back(uint8_t(i + 1));
  put(b, first, 8); put(b, last, 8); put(b, stamp, 8); put(b, es.size(), 4); put(b, 0, 4);
  for (auto &e : es) {put(b, e.w, 4); put(b, 0, 4); put(b, e.lba, 8); put(b, e.n, 8);}
  return b;
}
static PongMap m;
static bool ok(const Bytes &b) {return pongParseMap(b.data(), b.size(), &m);}
int main(int argc, char **argv) {
  if (argc == 2) {   // a map from pongmap.py
    FILE *f = fopen(argv[1], "rb"); Bytes b(1 << 16); b.resize(fread(b.data(), 1, b.size(), f)); fclose(f); uint64_t run;
    assert(ok(b) && m.blocks[0] == 6 && m.blocks[1] == 1 && m.blocks[2] == 2 && m.stamp == 190);
    assert(pongLocate(&m, 0, 5, &run) == 151 && pongLocate(&m, 2, 0, &run) == 180 && m.id[15] == 15);
    return 0;
  }
  const std::vector<E> good = {{0,200,10},{1,300,5},{0,150,4},{2,400,8},{2,900,101}};
  assert(ok(make(100, 1000, 120, good)));
  assert(m.blocks[0] == 14 && m.blocks[1] == 5 && m.blocks[2] == 109);
  uint64_t run;
  assert(pongLocate(&m, 0, 0, &run) == 200 && run == 10);
  assert(pongLocate(&m, 0, 9, &run) == 209 && run == 1);
  assert(pongLocate(&m, 0, 10, &run) == 150 && run == 4);      // next piece, lower on the disk
  assert(pongLocate(&m, 0, 14, &run) == 0 && run == 0);        // past the window
  assert(pongLocate(&m, 2, 108, &run) == 1000 && run == 1);    // last block of userdata
  auto with = [&](E e) {auto es = good; es.push_back(e); return make(100, 1000, 120, es);};
  assert(ok(with({1,210,90})));
  assert(!ok(with({1,209,1})));  assert(!ok(with({1,195,6})));  assert(!ok(with({1,190,50})));   // shares blocks
  assert(!ok(with({1,1001,1}))); assert(!ok(with({1,1000,2}))); assert(!ok(with({1,99,1})));     // outside userdata
  assert(!ok(with({1,100,1})));                                  // userdata's own first block (Android's superblock)
  assert(!ok(with({1,700,UINT64_MAX}))); assert(!ok(with({3,700,1}))); assert(!ok(with({1,700,0})));
  assert(!ok(with({1,115,10})));                                 // the stamp
  assert(!ok(make(100, 1000, 120, {{0,200,1},{1,300,1}})));       // no Data
  assert(!ok(make(0, 1000, 120, good))); assert(!ok(make(100, 1000, 1001, good)));
  auto cut = make(100, 1000, 120, good); cut.pop_back(); assert(!ok(cut)); cut.clear(); assert(!ok(cut));
  std::vector<E> many = {{0,200,1},{1,202,1},{2,204,1}}; for (uint64_t i = 0; many.size() <= kPongMaxExtents; ++i) many.push_back({0,300+2*i,1});
  assert(!ok(make(100, 100000, 120, many))); many.pop_back(); assert(ok(make(100, 100000, 120, many)));
  assert(ok(make(100, 1000, 120, good)));
  uint8_t stamp[4096] = {}; assert(!pongStampMatches(&m, stamp));
  memcpy(stamp, "PONGSTMP", 8); assert(!pongStampMatches(&m, stamp)); memcpy(stamp + 8, m.id, 16); assert(pongStampMatches(&m, stamp));
}
'''
with tempfile.TemporaryDirectory() as work:
    cpp, exe = Path(work) / 't.cpp', Path(work) / 't'
    cpp.write_text(SOURCE)
    compiler = str(Path.home() / 'hakios/build/compiler/build/bin/clang')
    compiler = next((c for c in ('c++', 'g++', 'clang++') if subprocess.run(['which', c], capture_output=True).returncode == 0), compiler)
    subprocess.run([compiler, '-std=c++17', '-fsanitize=address,undefined', '-I', str(DRIVERS), str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    sys.path.insert(0, str(DRIVERS.parent.parent / 'tools/storage'))
    from pongmap import pieces, storage_map
    text = lambda *rows, pin=1: f'bytes {4096 * sum(r[2] for r in rows)}\npinned {pin}\n' + ''.join('%d %d %d\n' % r for r in rows) + 'end\n'
    ios = [pieces(text((0, 20, 2), (2, 22, 2), (4, 50, 2)), 'os'), pieces(text((0, 60, 1)), 'sys'), pieces(text((0, 80, 2)), 'data')]
    assert ios[0] == (24576, [(20, 4), (50, 2)])
    stamp = pieces(text((0, 90, 1)), 'stamp')
    out = Path(work) / 'map'
    out.write_bytes(storage_map(100, 1000, bytes(range(16)), ios, stamp))
    subprocess.run([str(exe), str(out)], check=True)
    def refused(call):
        try: call()
        except ValueError: return True
    assert refused(lambda: pieces(text((0, 20, 2), pin=0), 'x')) and refused(lambda: pieces(text((0, 20, 2))[:-4], 'x'))
    assert refused(lambda: pieces(text((0, 20, 2), (3, 30, 1)), 'x')) and refused(lambda: pieces('error open 2\n', 'x'))
    assert refused(lambda: storage_map(100, 1000, bytes(16), ios[:2] + [pieces(text((0, 60, 1)), 'd')], stamp))     # shares SystemOS
    assert refused(lambda: storage_map(100, 1000, bytes(16), ios[:2] + [pieces(text((0, 900, 2)), 'd')], stamp))    # past userdata
    assert refused(lambda: storage_map(100, 1000, bytes(16), ios, pieces(text((0, 50, 1)), 's')))                   # stamp inside OS
print('OK')
