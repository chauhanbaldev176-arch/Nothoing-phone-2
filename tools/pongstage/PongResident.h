// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongStage -> DarwinBoot hand-off: an EFI configuration table naming the XNU window that
// PongStage already allocated (EfiLoaderCode) and the root image resident inside it.
// The same file is added to DarwinBoot by patches/ramroot/0001; tests/test_core.py keeps them equal.
#ifndef PONG_RESIDENT_H
#define PONG_RESIDENT_H

// {8fcb6abf-a0c9-41db-85c2-cb7d55cd99bf}
#define PONG_RESIDENT_TABLE_GUID \
  { 0x8fcb6abf, 0xa0c9, 0x41db, { 0x85, 0xc2, 0xcb, 0x7d, 0x55, 0xcd, 0x99, 0xbf } }

#define PONG_RESIDENT_MAGIC    0x31534552474e4f50ULL  // "PONGRES1"
#define PONG_RESIDENT_VERSION  1
#define PONG_WINDOW_SLACK      0x200000ULL            // the kernel's offset inside a 2 MiB block
#define PONG_IMAGE_OFFSET      0x8000000ULL           // 128 MiB: kernel, BSS below it (HakiOS RESIDENT_RD_OFFSET)
#define PONG_IMAGE_TAIL        0x4000000ULL           // 64 MiB kept after the image for args/ADT/seed/trust cache
#define PONG_IMAGE_MAX         0xFFFFF000ULL          // xnu memdev mdSize is 32-bit pages: (mdSize << 12) must not wrap

typedef struct {
  unsigned long long Magic;
  unsigned int       Version;
  unsigned int       ImageCrc32;   // CRC-32 (IEEE) of the whole image, checked again just before hand-off
  unsigned long long WindowBase;   // 2 MiB aligned start of the allocation
  unsigned long long WindowBytes;  // allocated bytes = XnuBytes + PONG_WINDOW_SLACK
  unsigned long long XnuBytes;     // boot_args MemorySize; replaces the ADT darwinboot-memory-size
  unsigned long long ImageOffset;  // from WindowBase; PONG_IMAGE_OFFSET
  unsigned long long ImageBytes;   // 0: window test, no root image (RAMDisk is hidden from XNU)
} PONG_RESIDENT_TABLE;

// Window-size bound shared with DarwinBoot's DarwinWindowSizeValid (256 MiB..8 GiB, 2 MiB aligned).
static inline int PongXnuBytesValid(unsigned long long size) {
  return size >= 0x10000000ULL && size <= 0x200000000ULL && !(size & 0x1fffffULL);
}

// 1 when the table is self-consistent: window aligned, image inside it with room around it.
static inline int PongResidentValid(const PONG_RESIDENT_TABLE *t) {
  if (t->Magic != PONG_RESIDENT_MAGIC || t->Version != PONG_RESIDENT_VERSION) { return 0; }
  if (!PongXnuBytesValid(t->XnuBytes) || t->WindowBytes != t->XnuBytes + PONG_WINDOW_SLACK) { return 0; }
  if ((t->WindowBase & 0x1fffffULL) || t->WindowBase > ~0ULL - t->WindowBytes) { return 0; }
  if (t->ImageBytes == 0) { return t->ImageOffset == 0; }
  if (t->ImageOffset != PONG_IMAGE_OFFSET || t->ImageBytes > PONG_IMAGE_MAX) { return 0; }
  // The image ends below XnuBytes - tail, so it stays inside the window whatever the kernel's offset.
  return t->XnuBytes > PONG_IMAGE_OFFSET + PONG_IMAGE_TAIL &&
         t->ImageBytes <= t->XnuBytes - PONG_IMAGE_OFFSET - PONG_IMAGE_TAIL;
}
#endif
