// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// iOS lives in pinned files inside Android's userdata. The boot image carries the blocks of those files (ADT property
// "pong,storage-map", written by tools/storage/pongmap.py): the driver can reach nothing else, and writes nothing else.
// Layout, little endian: "PONGMAP1", id[16], first u64, last u64 (userdata, 4 KiB LBAs), stamp u64 (LBA of the stamp block),
// count u32, zero u32, then count * {window u32 (0 OS, 1 SystemOS, 2 Data), zero u32, lba u64, blocks u64} in file order.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
enum : uint32_t { kPongMapHeader = 56, kPongMapEntry = 24, kPongMaxExtents = 1024, kPongMapWindows = 3 };
struct PongExtent {uint32_t window; uint64_t lba, blocks;};
struct PongMap {
  uint8_t id[16];
  uint64_t first, last, stamp, blocks[kPongMapWindows];
  uint32_t count;
  PongExtent extent[kPongMaxExtents];
};
static inline uint64_t pongLe(const uint8_t *at, unsigned bytes) {
  uint64_t value = 0;
  while (bytes--) value = value << 8 | at[bytes];
  return value;
}
// False unless every piece is inside userdata, none share a block, and all three windows exist.
static inline bool pongParseMap(const uint8_t *data, size_t size, PongMap *map) {
  memset(map, 0, sizeof(*map));
  if (!data || size < kPongMapHeader || memcmp(data, "PONGMAP1", 8)) return false;
  memcpy(map->id, data + 8, 16);
  map->first = pongLe(data + 24, 8); map->last = pongLe(data + 32, 8); map->stamp = pongLe(data + 40, 8);
  map->count = uint32_t(pongLe(data + 48, 4));
  if (!map->first || map->last < map->first || map->last > UINT32_MAX || map->stamp <= map->first || map->stamp > map->last ||
      !map->count || map->count > kPongMaxExtents || size != kPongMapHeader + size_t(map->count) * kPongMapEntry) return false;
  for (uint32_t i = 0; i < map->count; ++i) {
    const uint8_t *at = data + kPongMapHeader + i * kPongMapEntry;
    PongExtent &e = map->extent[i];
    e.window = uint32_t(pongLe(at, 4)); e.lba = pongLe(at + 8, 8); e.blocks = pongLe(at + 16, 8);
    if (e.window >= kPongMapWindows || !e.blocks || e.lba <= map->first || e.lba > map->last || e.blocks > map->last - e.lba + 1 ||
        (map->stamp >= e.lba && map->stamp - e.lba < e.blocks)) return false;
    for (uint32_t j = 0; j < i; ++j)
      if (e.lba < map->extent[j].lba + map->extent[j].blocks && map->extent[j].lba < e.lba + e.blocks) return false;
    map->blocks[e.window] += e.blocks;
  }
  for (uint64_t blocks : map->blocks) if (!blocks) return false;
  return true;
}
// The LBA of a window's 4 KiB block, and how many blocks follow it in the same piece. 0 when outside the window.
static inline uint64_t pongLocate(const PongMap *map, uint32_t window, uint64_t block, uint64_t *run) {
  for (uint32_t i = 0; i < map->count; ++i) {
    const PongExtent &e = map->extent[i];
    if (e.window != window) continue;
    if (block < e.blocks) {*run = e.blocks - block; return e.lba + block;}
    block -= e.blocks;
  }
  *run = 0;
  return 0;
}
// The stamp block is "PONGSTMP" and the map's id. It is gone once Android has deleted or reformatted the files.
static inline bool pongStampMatches(const PongMap *map, const uint8_t *block) {
  return !memcmp(block, "PONGSTMP", 8) && !memcmp(block + 8, map->id, 16);
}
