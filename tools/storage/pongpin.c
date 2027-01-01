// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runs on the phone as root, without libc.
//   pongpin make FILE BYTES   create FILE, pin it (f2fs never moves it again), allocate BYTES, then map
//   pongpin map FILE          print "bytes N", "pinned 0|1" and one "LOGICAL PHYSICAL BLOCKS" line per piece (4 KiB blocks)
// PHYSICAL is relative to the block device f2fs is on, which on pong is userdata itself. "map" only reads.
#include <stdint.h>
#include <stddef.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#ifdef __aarch64__
#include <asm-generic/unistd.h>   // arm64's table; the PC's headers hide its 64-bit lseek
#define __NR_lseek 62
#else
#include <asm/unistd.h>
#endif
#define F2FS_IOC_SET_PIN_FILE _IOW(0xf5, 13, uint32_t)
#define F2FS_IOC_GET_PIN_FILE _IOR(0xf5, 14, uint32_t)
static long sys(long n, long a, long b, long c, long d) {
#ifdef __aarch64__
  register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d;
  __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
  return x0;
#else
  register long r10 __asm__("r10") = d; long r;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
  return r;
#endif
}
static void text(const char *s) {size_t n = 0; while (s[n]) ++n; sys(__NR_write, 1, (long)s, (long)n, 0);}
static void number(uint64_t v, const char *after) {
  char b[24], *p = b + 23; *p = 0;
  do *--p = (char)('0' + v % 10); while (v /= 10);
  text(p); text(after);
}
static int fail(const char *what, long error) {text("error "); text(what); text(" "); number((uint64_t)-error, "\n"); return 1;}
static int same(const char *a, const char *b) {while (*a && *a == *b) ++a, ++b; return *a == *b;}
static union {struct fiemap head; uint8_t room[sizeof(struct fiemap) + 256 * sizeof(struct fiemap_extent)];} query;

static int map(long fd) {
  long size = sys(__NR_lseek, fd, 0, 2, 0);
  uint32_t pinned = 0;
  if (size <= 0) return fail("size", size);
  if (size & 4095) return fail("size is not whole blocks", 0);
  text("bytes "); number((uint64_t)size, "\n");
  text("pinned "); number(sys(__NR_ioctl, fd, F2FS_IOC_GET_PIN_FILE, (long)&pinned, 0) >= 0 && pinned != 0xffffffffU ? 1 : 0, "\n");
  for (uint64_t at = 0; at < (uint64_t)size;) {
    query.head.fm_start = at; query.head.fm_length = (uint64_t)size - at; query.head.fm_flags = FIEMAP_FLAG_SYNC;
    query.head.fm_extent_count = 256; query.head.fm_mapped_extents = 0;
    long e = sys(__NR_ioctl, fd, FS_IOC_FIEMAP, (long)&query, 0);
    if (e < 0) return fail("fiemap", e);
    if (!query.head.fm_mapped_extents) return fail("file has a hole", 0);
    for (uint32_t i = 0; i < query.head.fm_mapped_extents && at < (uint64_t)size; ++i) {
      const struct fiemap_extent *x = &query.head.fm_extents[i];
      const uint32_t bad = FIEMAP_EXTENT_UNKNOWN | FIEMAP_EXTENT_DELALLOC | FIEMAP_EXTENT_ENCODED | FIEMAP_EXTENT_NOT_ALIGNED |
                           FIEMAP_EXTENT_DATA_INLINE | FIEMAP_EXTENT_DATA_TAIL | FIEMAP_EXTENT_SHARED;
      if (x->fe_logical != at) return fail("file has a hole", 0);
      if ((x->fe_flags & bad) || ((x->fe_physical | x->fe_length) & 4095) || !x->fe_length || !x->fe_physical) return fail("unusable piece", 0);
      uint64_t bytes = x->fe_length < (uint64_t)size - at ? x->fe_length : (uint64_t)size - at;
      number(at / 4096, " "); number(x->fe_physical / 4096, " "); number(bytes / 4096, "\n");
      at += bytes;
    }
  }
  text("end\n");
  return 0;
}
static int run(long argc, char **argv) {
  if (argc == 3 && same(argv[1], "map")) {
    long fd = sys(__NR_openat, -100, (long)argv[2], 0 /* O_RDONLY */, 0);
    return fd < 0 ? fail("open", fd) : map(fd);
  }
  if (argc == 4 && same(argv[1], "make")) {
    uint64_t bytes = 0; uint32_t pin = 1;
    for (const char *p = argv[3]; *p; ++p) {
      if (*p < '0' || *p > '9' || bytes > (1ULL << 40)) return fail("BYTES", 0);
      bytes = bytes * 10 + (uint64_t)(*p - '0');
    }
    if (!bytes || (bytes & 4095)) return fail("BYTES must be whole 4 KiB blocks", 0);
    long fd = sys(__NR_openat, -100, (long)argv[2], 2 | 0100 | 0200 /* O_RDWR|O_CREAT|O_EXCL: never an existing file */, 0600), e;
    if (fd < 0) return fail("create", fd);
    if ((e = sys(__NR_ioctl, fd, F2FS_IOC_SET_PIN_FILE, (long)&pin, 0)) < 0 || (e = sys(__NR_fallocate, fd, 0, 0, (long)bytes)) < 0 ||
        (e = sys(__NR_fsync, fd, 0, 0, 0)) < 0) {
      sys(__NR_unlinkat, -100, (long)argv[2], 0, 0);
      return fail("pin or allocate (file removed)", e);
    }
    return map(fd);
  }
  text("usage: pongpin map FILE | make FILE BYTES\n");
  return 2;
}
__attribute__((used)) void entry(long *stack) {sys(__NR_exit, run(stack[0], (char **)(stack + 1)), 0, 0, 0); __builtin_unreachable();}
#ifdef __aarch64__
__asm__(".globl _start\n_start: mov x0, sp\n bl entry\n");
#else
__asm__(".globl _start\n_start: mov %rsp, %rdi\n and $-16, %rsp\n call entry\n");
#endif
