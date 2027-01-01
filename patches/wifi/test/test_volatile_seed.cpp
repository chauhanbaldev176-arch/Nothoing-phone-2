// Host check for VolatileSeed.h: c++ -std=c++17 -I<NativeRamBlock dir> test_volatile_seed.cpp && ./a.out
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "VolatileSeed.h"

struct Buf {
  std::vector<uint8_t> data;
  int allocs = 0, limit = 1 << 30;
  uint8_t *allocate() { return ++allocs > limit ? nullptr : static_cast<uint8_t *>(calloc(1, 4096)); }
  uint64_t read(uint64_t at, void *p, uint64_t n) { memcpy(p, data.data() + at, n); return n; }
  uint64_t copy(uint64_t at, const void *p, uint64_t n) { memcpy(data.data() + at, p, n); return n; }
};

int main() {
  // 4 GiB disk (above the 2 GiB sparse limit) with one nonzero seed page at index 3.
  SeedDisk seed;
  seed.bytes = 4ULL << 30;
  uint64_t idx = 3;
  uint8_t *seedPage = static_cast<uint8_t *>(malloc(4096));
  memset(seedPage, 0xAA, 4096);
  seed.index = &idx; seed.page = &seedPage; seed.count = seed.capacity = 1;

  SeedOverlay ov;
  ov.leaves = SeedOverlay::leavesFor(seed.bytes);
  assert(ov.leaves == (4ULL << 30) / 4096 / 512);
  ov.leaf = static_cast<uint8_t ***>(calloc(ov.leaves, sizeof(uint8_t **)));
  bool oom;

  // Unwritten zero page reads as zeros; seed page reads as seed.
  Buf b; b.data.assign(4096, 0x11);
  assert(seedVolatileIO(seed, ov, false, 0, 4096, b, oom) == 4096 && b.data[0] == 0 && b.data[4095] == 0);
  assert(seedVolatileIO(seed, ov, false, 3 * 4096, 4096, b, oom) == 4096 && b.data[0] == 0xAA);

  // Partial (512-byte) write into the seed page keeps the rest of the seed page (copy-on-write).
  b.data.assign(512, 0x55);
  assert(seedVolatileIO(seed, ov, true, 3 * 4096 + 512, 512, b, oom) == 512 && !oom);
  b.data.assign(4096, 0);
  assert(seedVolatileIO(seed, ov, false, 3 * 4096, 4096, b, oom) == 4096);
  assert(b.data[0] == 0xAA && b.data[512] == 0x55 && b.data[1023] == 0x55 && b.data[1024] == 0xAA);
  assert(seedPage[512] == 0xAA);  // the seed itself is never modified

  // A write spanning a page boundary near the end of the disk (last leaf).
  uint64_t end = seed.bytes - 4096 - 100;
  b.data.assign(200, 0x77);
  assert(seedVolatileIO(seed, ov, true, end, 200, b, oom) == 200);
  b.data.assign(200, 0);
  assert(seedVolatileIO(seed, ov, false, end, 200, b, oom) == 200 && b.data[0] == 0x77 && b.data[199] == 0x77);
  assert(ov.resident == 3 * 4096);

  // Out of range is refused; allocation failure is reported as noMemory.
  assert(seedVolatileIO(seed, ov, true, seed.bytes - 10, 20, b, oom) == 0);
  Buf f; f.data.assign(4096, 1); f.limit = 0;
  assert(seedVolatileIO(seed, ov, true, 1ULL << 31, 4096, f, oom) == 0 && oom);

  puts("volatile seed: PASS");
  return 0;
}
