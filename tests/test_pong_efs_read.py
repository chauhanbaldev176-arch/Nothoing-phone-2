#!/usr/bin/env python3
"""The modem's data partitions on a fake UFS device, through the real command path: they are read whole or not at all, and no write, or any
other command than READ(10), can reach their LUN."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

DRIVERS = Path(__file__).resolve().parents[1] / 'drivers'
SOURCE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <vector>
typedef int IOReturn;
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady, kIOReturnBusy, kIOReturnIOError, kIOReturnTimeout, kIOReturnUnsupported, kIOReturnNotWritable, kIOReturnError };
enum { kMicrosecondScale = 1000, kMillisecondScale = 1000000 };
struct IOLock { int held; };
static void IOLockLock(IOLock *l) {assert(!l->held); l->held = 1;}
static void IOLockUnlock(IOLock *l) {assert(l->held); l->held = 0;}
static void *IOMallocData(size_t n) {return malloc(n);}
static void IOFreeData(void *p, size_t n) {for (size_t i = 0; i < n; i += 4096) assert(!((uint8_t *)p)[i] || n == 6 * 4096); free(p);}
static uint64_t now;
static uint64_t mach_absolute_time() {return now;}
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *end) {*end = now + uint64_t(n) * scale;}
static void IODelay(unsigned us) {now += us * 1000;}
static void IOSleep(unsigned ms) {now += ms * 1000000ull;}
struct SHA256_CTX {}; static void SHA256_Init(SHA256_CTX *) {} static void SHA256_Update(SHA256_CTX *, const void *, size_t) {} static void SHA256_Final(uint8_t *, SHA256_CTX *) {}
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
static UfsRootDiagnostics gRootDiagnostic;
static struct {uintptr_t hc; uint8_t *virt; uint64_t phys, blocks; IOLock *lock; bool ready, poisoned, writable;} gHost;
static uint32_t regs[64];
static void device();
static uint32_t read32(uintptr_t, unsigned at) {return regs[at / 4];}
static void hostWrite(unsigned at, uint32_t v) {if (at == 0x20) regs[8] &= ~v; else if (at == 0x58) device(); else regs[at / 4] = v;}
static void cacheCivac(const void *, size_t) {}
static void cacheInvalidate(const void *, size_t) {}
static IOReturn recordTransport(IOReturn r, uint32_t) {return r;}
#include "RootCommands.h"
#include "RootLayout.h"
#include "PongEfsRead.h"
// UfsQueue.h's: they wait until no queued command of iOS's own disk is under way. A command beside one would end storage.
static unsigned queued, waits;
static void hostLock() {IOLockLock(gHost.lock); if (queued) {queued = 0; ++waits;}}
static void hostUnlock() {IOLockUnlock(gHost.lock); queued = 1;}

static std::vector<uint8_t> efs(kEfsLunBlocks * 4096u), root(64 * 4096u);
static unsigned commands[256][256], attention, failAt;  // [lun][opcode]
static uint8_t failStatus;
static bool hang;
static void device() {
  uint8_t *u = gHost.virt + kUcdOffset, *r = u + kRspOffset;
  uint32_t *utrd = (uint32_t *)gHost.virt, *prd = (uint32_t *)(u + kPrdtOffset);
  assert(gHost.lock->held && u[0] == 1 && (u[2] != kEfsLun || !queued));
  const uint8_t lun = u[2], op = u[16];
  commands[lun][op]++;
  if (hang) {regs[0x58 / 4] = 1; return;}
  memset(r, 0, 512); r[0] = 0x21; r[2] = lun; r[3] = u[3];
  utrd[2] = 0;
  if (lun == kEfsLun) {
    assert(op == 0x28 && u[1] == 0x40 && ((utrd[0] >> 25) & 3) == 2);
    if (attention) {--attention; r[7] = 2; return;}
    if (failAt && !--failAt) {r[7] = failStatus; if (!failStatus) {r[1] = 0x20; r[15] = 4;} return;}
  }
  std::vector<uint8_t> &disk = lun == kEfsLun ? efs : root;
  const uint64_t at = uint64_t(loadBe32(u + 18)) * 4096, n = (uint32_t(u[23]) << 8 | u[24]) * 4096u;
  assert(n && prd[3] + 1 == n && at + n <= disk.size());
  uint8_t *data = (uint8_t *)(uintptr_t)(prd[0] | uint64_t(prd[1]) << 32);
  assert(data == gHost.virt + kDataOffset);
  if (op == 0x28) memcpy(data, disk.data() + at, n);
  else {assert(op == 0x2a && lun == 0); memcpy(disk.data() + at, data, n);}
}
static void put(uint8_t *p, uint64_t v, int n) {while (n--) {*p++ = uint8_t(v); v >>= 8;}}
struct Entry {const char *name; uint32_t first, blocks;};
static const EfsPart parts[kEfsCount] = {{"modemst1", 640}, {"modemst2", 640}, {"fsg", 640}, {"fsc", 32}};
static const std::vector<Entry> good = {{"ALIGN_TO_128K_2", 6, 26}, {"modemst1", 32, 640}, {"modemst2", 672, 640}, {"fsg", 1312, 640}, {"fsc", 1952, 32}, {"fsgx", 1984, 8}};
static void table(const std::vector<Entry> &es) {
  uint8_t *h = efs.data() + 4096, *e = h + 4096;
  memset(h, 0, 5 * 4096);
  for (size_t i = 0; i < es.size(); ++i) {
    uint8_t *at = e + 128 * i; at[0] = 1; put(at + 32, es[i].first, 8); put(at + 40, es[i].first + uint64_t(es[i].blocks) - 1, 8);
    for (size_t c = 0; es[i].name[c]; ++c) at[56 + 2 * c] = es[i].name[c];
  }
  memcpy(h, "EFI PART", 8); put(h + 8, 0x10000, 4); put(h + 12, 92, 4); put(h + 24, 1, 8); put(h + 32, kEfsLunBlocks - 1, 8);
  put(h + 40, 6, 8); put(h + 48, kEfsLunBlocks - 6, 8); put(h + 72, 2, 8); put(h + 80, 128, 4); put(h + 84, 128, 4);
  put(h + 88, rootCrc32(e, 128 * 128), 4); put(h + 16, rootCrc32(h, 92, true), 4);
}
static uint8_t *copy[4]; static uint32_t bytes[4];
static const char *run(const EfsPart *p = parts) {
  memset(copy, 0, sizeof copy);
  const char *why = efsCopy(p, copy, bytes);
  assert(!gHost.lock->held);
  if (!gHost.poisoned) for (uint32_t i = 0; i < kDataMax; ++i) assert(!gHost.virt[kDataOffset + i]);  // nothing left in the shared buffer
  if (why) for (auto c : copy) assert(!c);
  return why;
}
static void drop() {for (int i = 0; i < 4; ++i) {free(copy[i]); copy[i] = nullptr;}}
int main() {
  IOLock lock = {};
  gHost.virt = (uint8_t *)aligned_alloc(4096, kDmaBytes + 4096 - kDmaBytes % 4096); memset(gHost.virt, 0, kDmaBytes);
  gHost.phys = (uintptr_t)gHost.virt; gHost.lock = &lock; gHost.blocks = 64; gHost.ready = gHost.writable = true;
  srand(1); for (auto &b : efs) b = uint8_t(rand());
  table(good);
  const std::vector<uint8_t> before = efs;

  attention = 2;
  assert(!run());
  const uint32_t first[4] = {32, 672, 1312, 1952};
  for (int i = 0; i < 4; ++i) assert(bytes[i] == parts[i].blocks * 4096 && !memcmp(copy[i], efs.data() + first[i] * 4096ull, bytes[i]));
  drop();

  // Writes to the four partitions, and to their LUN at all, by every command the driver can build: refused before the controller sees them.
  memset(gHost.virt + kDataOffset, 0x5a, kDataMax);
  const unsigned reads = commands[kEfsLun][0x28];
  uint32_t scsi;
  for (unsigned p = 0; p < 4; ++p) {
    gHost.blocks = kEfsLunBlocks;
    IOLockLock(&lock);
    assert(hostWrite4kLocked(kEfsLun, first[p], 1) == kIOReturnUnsupported);
    assert(hostRead4kLocked(kEfsLun, first[p], 1) == kIOReturnUnsupported);
    IOLockUnlock(&lock);
  }
  for (unsigned lun = 1; lun < 256; ++lun) for (unsigned op = 0; op < 256; ++op) for (unsigned d = 0; d < 3; ++d) for (unsigned n : {6u, 10u, 16u}) {
    uint8_t cdb[16] = {uint8_t(op), 0x08}; cdb[8] = d ? 1 : 0;
    if (op == 0x1b && lun == 0xd0) continue;  // the power condition of the UFS device LUN
    assert(hostScsiDir(uint8_t(lun), cdb, n, d, d ? 4096 : 0, 1000, &scsi) == kIOReturnUnsupported);
  }
  assert(commands[kEfsLun][0x28] == reads);
  IOLockLock(&lock); assert(hostWrite4kLocked(0, 5, 1) == kIOReturnSuccess); IOLockUnlock(&lock);  // LUN 0 goes on working
  assert(root[5 * 4096] == 0x5a);
  memset(gHost.virt + kDataOffset, 0, kDataMax);

  // Any difference is a refusal.
  assert(!strcmp(run(kEfsParts), "partition size not recorded (PongEfsRead.h)") || kEfsParts[0].blocks);
  for (size_t i = 1; i < 5; ++i) {
    auto t = good; t[i].blocks--; table(t); assert(strstr(run(), "differs"));
    t = good; t[i].name = "other"; table(t); assert(strstr(run(), "missing"));
    t = good; t[5] = t[i]; table(t); assert(strstr(run(), "twice"));
    t = good; t[i].first = kEfsLunBlocks - 8; table(t); assert(strstr(run(), "bounds"));
    t = good; t[i].first = 0; table(t); assert(strstr(run(), "bounds"));
  }
  table(good); efs[4096 + 16] ^= 1; assert(strstr(run(), "not as expected"));
  table(good); efs[2 * 4096 + 700] ^= 1; assert(strstr(run(), "CRC"));
  table(good); assert(efs == before);
  assert(!efsRead(kEfsLunBlocks, 1, nullptr) && !efsRead(0, 0, nullptr) && !efsRead(1, UINT32_MAX, nullptr));

  // A refused or short command is an error that leaves storage working; it is tried four times.
  failStatus = 8; attention = 4; assert(run()); assert(gHost.ready && !gHost.poisoned);
  for (unsigned at = 1; at < 12; ++at) for (uint8_t status : {0, 2}) {failAt = at; failStatus = status; assert(!run()); drop(); failAt = 0;}
  gHost.ready = false; assert(run()); gHost.ready = true;
  assert(efs == before);
  for (unsigned op = 0; op < 256; ++op) assert(op == 0x28 || !commands[kEfsLun][op]);
  hang = true; assert(run() && gHost.poisoned && commands[kEfsLun][0x28]);  // no answer: no second command
  puts("OK");
}
'''


class EfsRead(unittest.TestCase):
    def test_fake_device(self):
        with tempfile.TemporaryDirectory() as t:
            (Path(t) / 't.cpp').write_text(SOURCE)
            subprocess.run(['clang++', '-std=c++17', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-Wno-unused-const-variable',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(DRIVERS / 'NativeUfs'), t + '/t.cpp', '-o', t + '/t'], check=True)
            subprocess.run([t + '/t'], check=True)

    def test_source(self):
        """No other way in: one opcode, one caller, one stage; nothing read is shown."""
        code = lambda f: re.sub(r'//[^\n]*|/\*.*?\*/', '', f.read_text(), flags=re.S)
        reader = code(DRIVERS / 'NativeUfs/PongEfsRead.h')
        self.assertEqual(re.findall(r'ucd\[(\d+)\] = (0x\w+|kEfsLun)', reader), [('0', '0x01'), ('1', '0x40'), ('2', 'kEfsLun'), ('16', '0x28')])
        for word in ('0x2a', 'hostWrite', 'hostScsi', 'IOLog', 'printf', 'persist'):
            self.assertNotIn(word, reader)
        self.assertNotIn('IOLock', reader)  # hostLock: no queued command beside ours
        self.assertNotIn('ucd[2]', code(DRIVERS / 'NativeUfs/UfsQueue.h'))  # the queue zeroes its commands, so they go to LUN 0
        transport = code(DRIVERS / 'NativeUfs/DitingUfsTransport.cpp')
        self.assertIn('|| stage < 5) return', transport)
        self.assertEqual(len(re.findall(r'\befs\w+\(', transport)), 1)
        users = [f.name for f in DRIVERS.rglob('*') if f.suffix in ('.c', '.cpp', '.h') and 'pong_efs_read(' in f.read_text(errors='ignore')]
        self.assertEqual(sorted(users), ['DitingUfsTransport.cpp', 'PongModem27.cpp'])
        # The shared path's own allowlist: only LUN 0, and the power condition of the device LUN.
        allowed = re.search(r'bool allowed = (.*?);', code(DRIVERS / 'NativeUfs/RootCommands.h'), re.S).group(1)
        self.assertEqual(sorted(re.findall(r'lun == (\w+)', allowed)), ['0'] * 5 + ['0xd0'])


if __name__ == '__main__':
    unittest.main()
