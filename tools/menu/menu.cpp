// SPDX-License-Identifier: BSD-2-Clause-Patent
// The iOS/Android menu. It is the first 2 MiB of the "kernel" in boot_a, with Android's own kernel behind it (build.py). The phone's loader
// starts it as it would start Android: MMU and data cache off, x0 = the device tree.
//   Android: one jump to Android's kernel with the registers as they came. Nothing else has been touched but the picture on the screen.
//            Also what happens by itself after a few seconds, when the phone is only charging, and when anything here goes wrong.
//   iOS:     reads tools/storage/install.py's boot file (our UEFI and its RAM disk) from phone storage to where the phone's loader puts them
//            for `fastboot boot`, and starts it. From the first storage command on there is no way back but a restart.
// Storage is only read. The code for that is the iOS driver's own, drivers/NativeUfs.
#include <stddef.h>
#include <stdint.h>
#include "art.h"

#pragma GCC visibility push(hidden)
extern "C" {
extern uint8_t image_start[];
int snprintf(char *, size_t, const char *, ...);          // RootDiagnostics.h names it; never called
extern uint64_t entry[4];
[[noreturn]] void leave(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t pc);
[[noreturn]] void moved(uint64_t delta);                 // continue in the copy of this program `delta` bytes further on
[[noreturn]] void ios();
void *memcpy(void *to, const void *from, size_t n) {     // whole words when it can: with the MMU off every access goes to memory
  auto *d = static_cast<uint8_t *>(to); auto *s = static_cast<const uint8_t *>(from);
  if (!((uintptr_t(d) | uintptr_t(s)) & 7)) for (; n >= 8; n -= 8, d += 8, s += 8) *reinterpret_cast<volatile uint64_t *>(d) = *reinterpret_cast<const volatile uint64_t *>(s);
  while (n--) *const_cast<volatile uint8_t *>(d++) = *s++;
  return to;
}
void *memset(void *to, int c, size_t n) {for (auto *d = static_cast<volatile uint8_t *>(to); n--;) *d++ = uint8_t(c); return to;}
int memcmp(const void *a, const void *b, size_t n) {
  for (auto *x = static_cast<const uint8_t *>(a), *y = static_cast<const uint8_t *>(b); n--; ++x, ++y) if (*x != *y) return *x - *y;
  return 0;
}
int strcmp(const char *a, const char *b) {for (; *a && *a == *b; ++a, ++b) {} return uint8_t(*a) - uint8_t(*b);}
}
#pragma GCC visibility pop
namespace {
constexpr uint64_t kAndroid = 0x200000, kMap = 0x1f0000;                       // offsets in this image, as in build.py
constexpr uint64_t kUefi = 0xa8000000, kCopy = 0xa9000000, kTop = 0xb7fff000;  // the loader's own places; the screen begins at kTop + 4 KiB
constexpr uint64_t kTreeRoom = 0x200000, kUefiMax = 0x800000;
constexpr uint32_t kWide = 1080, kHigh = 2412;
constexpr unsigned kFirstSeconds = 20, kKeySeconds = 30;

uint64_t ticks() {uint64_t v; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v)); return v;}
uint64_t hz() {uint64_t v; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v)); return v ? v : 19200000;}
void waitUs(uint64_t us) {const uint64_t end = ticks() + us * hz() / 1000000; while (ticks() < end) {}}
[[noreturn]] void reset() {
#ifdef MENU_TEST
  __asm__ volatile("mov w0, %w0; hvc #0" :: "r"(0x84000009u) : "x0", "x1", "x2", "x3");
#else
  __asm__ volatile("mov w0, %w0; smc #0" :: "r"(0x84000009u) : "x0", "x1", "x2", "x3");
#endif
  for (;;) {}
}

// The screen, as the phone's loader left it: 32 bits a pixel at 0xb8000000.
volatile uint32_t *const kScreen = reinterpret_cast<volatile uint32_t *>(0xb8000000);
void box(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t colour) {
  for (unsigned j = y; j < y + h && j < kHigh; ++j) {
    unsigned i = x;
    if (i & 1) kScreen[j * kWide + i++] = colour;
    for (; i + 1 < x + w; i += 2) *reinterpret_cast<volatile uint64_t *>(&kScreen[j * kWide + i]) = uint64_t(colour) << 32 | colour;
    if (i < x + w) kScreen[j * kWide + i] = colour;
  }
}
void rounded(unsigned x, unsigned y, unsigned w, unsigned h, int r, uint32_t colour) {
  for (int j = 0; j < int(h); ++j) {
    const int d = j < r ? r - j : j >= int(h) - r ? j - int(h) + r + 1 : 0;
    int in = 0;
    while (d && (r - in) * (r - in) + d * d > r * r && in < r) ++in;
    box(x + in, y + j, w - 2 * in, 1, colour);
  }
}
uint32_t mix(uint32_t under, uint32_t over, uint32_t a) {
  uint32_t out = 0xff000000;
  for (unsigned s = 0; s < 24; s += 8) out |= (((under >> s & 255) * (255 - a) + (over >> s & 255) * a) / 255) << s;
  return out;
}
void text(const Art &art, unsigned x, unsigned y, uint32_t under, uint32_t over) {
  for (unsigned j = 0; j < art.high; ++j)
    for (unsigned i = 0; i < art.wide; ++i)
      if (const uint8_t a = kAlpha[art.at + j * art.wide + i]) kScreen[(y + j) * kWide + x + i] = mix(under, over, a);
}
void centred(const Art &art, unsigned y, uint32_t under, uint32_t over) {text(art, (kWide - art.wide) / 2, y, under, over);}

constexpr uint32_t kBlack = 0xff000000, kGrey = 0xff1c1c1e, kWhite = 0xffffffff, kDim = 0xff98989f, kBlue = 0xff0a84ff, kGreen = 0xff248a3d;
void card(unsigned y, const Art &art, bool on, uint32_t colour) {
  rounded(120, y, 840, 280, 56, on ? colour : kGrey);
  centred(art, y + (280 - art.high) / 2, on ? colour : kGrey, on ? kWhite : kDim);
}
void number(unsigned seconds) {
  box(400, 1700, 280, kDigits[0].high, kBlack);
  const unsigned tens = seconds / 10, ones = seconds % 10, w = kDigits[0].wide;
  if (tens) text(kDigits[tens], kWide / 2 - w, 1700, kBlack, kWhite);
  text(kDigits[ones], tens ? kWide / 2 : (kWide - w) / 2, 1700, kBlack, kWhite);
}
void message(const Art &art) {box(0, 0, kWide, kHigh, kBlack); centred(art, 1100, kBlack, kWhite);}

// Keys: bit 0 power, 1 volume up, 2 volume down. ~0 when they cannot be read.
#ifdef MENU_TEST
// The test's keys: {milliseconds since the start, keys from then on} at 0x60000000, up to a zero.
uint64_t gBegin;
void keysFind() {gBegin = ticks();}
uint32_t keys() {
  uint32_t k = 0;
  for (auto *p = reinterpret_cast<volatile uint32_t *>(0x60000000); *p && (ticks() - gBegin) * 1000 / hz() + 1 >= *p; p += 2) k = p[1];
  return k;
}
#else
// The PMIC's own words for its keys through the arbiter's read-only window; the same steps as drivers/NativeHid27/DitingButtons27.cpp.
uint32_t reg(uint64_t at) {const uint32_t v = *reinterpret_cast<volatile uint32_t *>(at); __asm__ volatile("dsb sy"); return v;}
int gChannel[2] = {-1, -1};                              // power and volume down (0x013), volume up (0x18d)
bool gV7;
void keysFind() {
  const uint32_t version = reg(0x0c400000), count = reg(0x0c400004) & 0x7ff;
  if (version < 0x50000000u || version >= 0x80000000u) return;
  gV7 = version >= 0x70000000u;
  if (!count || count > (gV7 ? 1024u : 512u)) return;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t map = reg(0x0c400000 + (gV7 ? 0x2000u : 0x900u) + 4 * i), id = map >> 8 & 0xfff;
    if (!map || (id != 0x013 && id != 0x18d)) continue;
    int &channel = gChannel[id == 0x18d];
    if (channel < 0 || !(reg(0x0c42d000 + (gV7 ? 0 : 0x700u) + 4 * i) & 7)) channel = int(i);
  }
}
bool pmic(int channel, uint8_t at, uint8_t *out) {
  if (channel < 0) return false;
  const uint64_t base = 0x0c440000 + uint64_t(gV7 ? 0x20u : 0x80u) * unsigned(channel);
  *reinterpret_cast<volatile uint32_t *>(base) = 1u << 27 | uint32_t(at) << 4;
  __asm__ volatile("dsb sy");
  const uint64_t end = ticks() + hz() / 500;
  uint32_t status;
  do status = reg(base + 8); while (!(status & 1) && ticks() < end);
  if ((status & 15) != 1) return false;
  *out = uint8_t(reg(base + 0x18));
  return true;
}
uint32_t keys() {
  uint8_t pon = 0, pin = 1;
  const bool a = pmic(gChannel[0], 0x10, &pon), b = pmic(gChannel[1], 0x10, &pin);
  return !a ? ~0u : uint32_t(pon >> 7 & 1) | uint32_t(b && !(pin & 1)) << 1 | uint32_t(pon >> 6 & 1) << 2;
}
#endif

uint32_t be32(const uint8_t *p) {return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];}
bool same(const uint8_t *a, const char *b) {for (;; ++a, ++b) {if (*a != uint8_t(*b)) return false; if (!*b) return true;}}
// The two places in /chosen that say where the RAM disk is; null unless both are there, of one size.
struct Tree {uint8_t *start = nullptr, *end = nullptr; uint32_t size = 0, bytes = 0;};
Tree tree(uint64_t at) {
  Tree t;
  auto *d = reinterpret_cast<uint8_t *>(at);
  if (!at || (at & 7) || be32(d) != 0xd00dfeed) return t;
  t.bytes = be32(d + 4);
  if (t.bytes < 64 || t.bytes > kTreeRoom - 0x1000) return t;
  const uint32_t words = be32(d + 8), names = be32(d + 12), length = be32(d + 36);
  if (words >= t.bytes || names >= t.bytes || length > t.bytes - words) return t;
  int depth = 0, chosen = -1;
  for (uint32_t o = words; o + 4 <= words + length;) {
    const uint32_t token = be32(d + o); o += 4;
    if (token == 1) {
      if (++depth == 2 && same(d + o, "chosen")) chosen = depth;
      while (o < words + length && d[o]) ++o;
      o = (o + 4) & ~3u;
    } else if (token == 2) {if (depth-- == chosen) return t;}
    else if (token == 3) {
      const uint32_t n = be32(d + o), name = be32(d + o + 4); o += 8;
      if (n > t.bytes || o + n > words + length || names + name >= t.bytes) return t;
      if (depth == chosen && (n == 4 || n == 8)) {
        uint8_t **place = same(d + names + name, "linux,initrd-start") ? &t.start : same(d + names + name, "linux,initrd-end") ? &t.end : nullptr;
        if (place && (!t.size || t.size == n)) {*place = d + o; t.size = n;}     // in either order: pong's loader writes the end first
      }
      o = (o + n + 3) & ~3u;
    } else if (token != 4) return t;
  }
  return t;
}
uint64_t value(const uint8_t *p, uint32_t n) {return n == 8 ? uint64_t(be32(p)) << 32 | be32(p + 4) : be32(p);}
void setValue(uint8_t *p, uint32_t n, uint64_t v) {while (n--) {p[n] = uint8_t(v); v >>= 8;}}
// Plugged in while off, the phone starts Android only to draw a battery: no menu then. The word is in the boot settings after the RAM disk.
bool charging(const Tree &t) {
  if (!t.start || !t.end) return false;
  const uint64_t end = value(t.end, t.size), start = value(t.start, t.size);
  if (start < 0x80000000 || end <= start || end > kTop + 0x1000 || end - start < 0x10000) return false;
  static const char word[] = "androidboot.mode";
  for (uint64_t p = end - 0x10000; p + 40 < end; ++p) {
    auto *c = reinterpret_cast<const uint8_t *>(p);
    if (*c != 'a' || memcmp(c, word, sizeof(word) - 1)) continue;
    for (unsigned i = sizeof(word) - 1; i < 30; ++i) if (!memcmp(c + i, "charger", 7)) return true;
  }
  return false;
}
bool gTouched;                                           // storage or Android's kernel in memory: only a restart leads back
[[noreturn]] void android() {
  if (gTouched) reset();
  leave(entry[0], entry[1], entry[2], entry[3], reinterpret_cast<uint64_t>(image_start) + kAndroid);
}
[[noreturn]] void failed(const Art &art) {message(art); waitUs(6000000); reset();}

uint32_t crc32(const uint8_t *p, size_t n) {
  uint32_t c = ~0u;
  while (n--) {c ^= *p++; for (int i = 0; i < 8; ++i) c = c >> 1 ^ (0xedb88320u & -(c & 1));}
  return ~c;
}
#include "storage.h"
struct Piece {uint64_t lba, blocks;};
struct Map {char magic[8]; uint8_t id[16]; uint32_t count, zero; Piece piece[];};
struct Header {char magic[8]; uint8_t id[16]; uint32_t uefiBytes, uefiCrc; uint64_t diskBytes; uint32_t crc, zero;};
// `blocks` blocks of the boot file from block `at`, straight to their place in memory.
bool load(uint64_t at, uint64_t blocks, uint64_t to, bool bar) {
  auto *map = reinterpret_cast<const Map *>(image_start + kMap);
  const uint64_t all = blocks;
  for (uint32_t i = 0; i < map->count && blocks; ++i) {
    const Piece p = map->piece[i];
    if (at >= p.blocks) {at -= p.blocks; continue;}
    while (at < p.blocks && blocks) {
      uint64_t n = p.blocks - at;
      if (n > 32) n = 32;
      if (n > blocks) n = blocks;
      if (!storageRead(p.lba + at, uint32_t(n), to)) return false;
      at += n; blocks -= n; to += n * 4096;
      if (bar) box(240, 1300, unsigned(600 * (all - blocks) / all), 12, kWhite);
    }
    at = 0;
  }
  return !blocks;
}
[[noreturn]] void unread() {storageNote(); failed(kNoStorage);}
}  // namespace

// Runs in the copy at kCopy: the loader's place at kUefi is free then.
extern "C" void ios() {
  auto *map = reinterpret_cast<const Map *>(image_start + kMap);
  if (memcmp(map->magic, "PONGBMAP", 8) || !map->count || map->count > 4000) failed(kNotInstalled);
  message(kStartingIos);
  box(240, 1300, 600, 12, kGrey);
  if (!storageStart()) unread();
  const uint64_t scratch = reinterpret_cast<uint64_t>(image_start) + 0x200000;
  auto *header = reinterpret_cast<const Header *>(scratch);
  gStep = "first block";
  if (!load(0, 1, scratch, false)) unread();
  if (memcmp(header->magic, "PONGBOOT", 8) || memcmp(header->id, map->id, 16) || header->crc != crc32(reinterpret_cast<const uint8_t *>(header), 40))
    failed(kNotInstalled);
  const uint64_t uefi = (uint64_t(header->uefiBytes) + 4095) / 4096, disk = (header->diskBytes + 4095) / 4096;
  const uint64_t at = kTop - disk * 4096, trees = at - kTreeRoom;
  if (!uefi || uefi * 4096 > kUefiMax || !disk || disk > 0xe000 || trees < scratch + 0x200000) failed(kNotInstalled);
  Tree t = tree(entry[0]);
  gStep = "device tree";
  if (!t.start || !t.end) unread();
  // The tree first: the RAM disk may be read over the place the loader gave it. Overlap is no problem downwards or into another place.
  if (entry[0] != trees) {
    if (entry[0] < trees + t.bytes && trees < entry[0] + t.bytes) {gStep = "tree in the way"; unread();}
    memcpy(reinterpret_cast<void *>(trees), reinterpret_cast<const void *>(entry[0]), (t.bytes + 7) & ~7u);
    t = tree(trees);
  }
  setValue(t.start, t.size, at);
  setValue(t.end, t.size, at + header->diskBytes);
  gStep = "uefi";
  if (!load(1, uefi, kUefi, false)) unread();
  gStep = "uefi sum";
  if (crc32(reinterpret_cast<const uint8_t *>(kUefi), header->uefiBytes) != header->uefiCrc) unread();
  gStep = "disk";
  if (!load(1 + uefi, disk, at, true)) unread();
  gStep = "disk start";
  if (memcmp(reinterpret_cast<const void *>(at), "PONGFAT1", 8)) unread();
  storageStop();
  leave(trees, 0, 0, 0, kUefi);
}

extern "C" [[noreturn]] void menu() {
  const Tree t = tree(entry[0]);
  if (charging(t)) android();
  keysFind();
  uint32_t last = keys();
  if (last == ~0u) android();
  box(0, 0, kWide, kHigh, kBlack);
  centred(kTitle, 560, kBlack, kWhite);
  centred(kHint, 1980, kBlack, kDim);
  centred(kSoon, 1600, kBlack, kDim);
#ifdef MENU_IOS_FIRST                                     // trials without anybody at the keys
  bool pickIos = true, drawn = false;
#else
  bool pickIos = false, drawn = false;
#endif
  unsigned shown = ~0u, bad = 0;
  uint64_t end = ticks() + kFirstSeconds * hz();
  for (;;) {
    if (!drawn) {
      card(820, kIos, pickIos, kBlue);
      card(1160, kAndroidName, !pickIos, kGreen);
      drawn = true;
    }
    const uint64_t now = ticks();
    if (now >= end) break;
    const unsigned left = unsigned((end - now + hz() - 1) / hz());
    if (left != shown) number(shown = left);
    waitUs(15000);
    const uint32_t k = keys();
    if (k == ~0u) {if (++bad > 100) android(); continue;}
    bad = 0;
    const uint32_t pressed = k & ~last;                  // a key held since power-on counts only after it was let go
    last = k;
    if (pressed & 6) {pickIos = !pickIos; drawn = false; end = ticks() + kKeySeconds * hz();}
    if (pressed & 1) break;
  }
  if (!pickIos) android();
  gTouched = true;
  const uint64_t delta = kCopy - reinterpret_cast<uint64_t>(image_start);
  memcpy(reinterpret_cast<void *>(kCopy), image_start, 0x200000);
  moved(delta);
}
extern "C" [[noreturn]] void fault() {android();}
