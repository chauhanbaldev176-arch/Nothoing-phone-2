#!/usr/bin/env python3
"""Host test of drivers/NativeUfs/UfsQueue.h against a simulated UFS controller: data, flush order, bounds and errors."""
import subprocess, tempfile
from pathlib import Path
DRIVERS = Path(__file__).resolve().parent.parent / 'drivers/NativeUfs'
SOURCE = r'''
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <strings.h>
#include <thread>
#include <vector>
#undef assert
#define assert(x) do {if (!(x)) {fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1);}} while (0)
// ---- the kernel, as far as the queue uses it
using IOReturn = int; using IOOptionBits = uint32_t; using IOByteCount = uint64_t; using wait_result_t = int; using thread_t = void *;
enum {kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady, kIOReturnBusy, kIOReturnIOError, kIOReturnTimeout, kIOReturnUnsupported,
      kIOReturnNotWritable, kIOReturnError, kIOReturnUnderrun, kIOReturnNoMemory};
enum {kIODirectionInOut, kIOMemoryPhysicallyContiguous, kIOMemoryMapperNone, kernel_task, KERN_SUCCESS = 0, THREAD_UNINT = 0,
      THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1};
enum : uint64_t {kMicrosecondScale = 1000, kMillisecondScale = 100000, kSecondScale = 50000000};   // ms and s run fast here
static uint64_t mach_absolute_time() {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static void clock_interval_to_deadline(uint32_t n, uint64_t scale, uint64_t *at) {*at = mach_absolute_time() + n * scale;}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
struct IOLock {std::mutex m; std::condition_variable cv; std::map<const void *, uint64_t> woken;};
static void IOLockLock(IOLock *l) {l->m.lock();}
static void IOLockUnlock(IOLock *l) {l->m.unlock();}
static void IOLockWakeup(IOLock *l, const void *event, bool) {++l->woken[event]; l->cv.notify_all();}
static int IOLockSleepDeadline(IOLock *l, const void *event, uint64_t until, int) {
  std::unique_lock<std::mutex> held(l->m, std::adopt_lock);
  const uint64_t seen = l->woken[event], now = mach_absolute_time();
  const bool up = l->cv.wait_for(held, std::chrono::nanoseconds(until > now ? until - now : 0), [&] {return l->woken[event] != seen;});
  held.release();
  return up ? THREAD_AWAKENED : THREAD_TIMED_OUT;
}
static int IOLockSleep(IOLock *l, const void *event, int) {return IOLockSleepDeadline(l, event, mach_absolute_time() + 1000000000000ULL, 0);}
static void IODelay(unsigned) {std::this_thread::yield();}
static void IOSleep(unsigned) {std::this_thread::yield();}
#define IOLog(...) ((void)0)
#define IOMallocType(T) new T()
#define IOFreeType(p, T) delete (p)
static void *IOMallocData(size_t n) {return malloc(n);}
static void IOFreeData(void *p, size_t) {free(p);}
static thread_local char self;
static thread_t IOThreadSelf() {return &self;}
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *arg, thread_t *out) {
  std::atomic<void *> made{nullptr};
  std::thread([&made, f, arg] {made = &self; f(arg, 0);}).detach();
  while (!made) std::this_thread::yield();
  *out = made;
  return 0;
}
struct IOMemoryDescriptor {
  std::vector<uint8_t> data;
  uint64_t readBytes(uint64_t at, void *to, uint64_t n) {assert(at + n <= data.size()); memcpy(to, data.data() + at, n); return n;}
  uint64_t writeBytes(uint64_t at, const void *from, uint64_t n) {assert(at + n <= data.size()); memcpy(data.data() + at, from, n); return n;}
};
struct IOBufferMemoryDescriptor {
  uint8_t *p; uint64_t n;
  static IOBufferMemoryDescriptor *inTaskWithOptions(int, int, uint64_t n, uint64_t align) {return new IOBufferMemoryDescriptor{static_cast<uint8_t *>(aligned_alloc(align, n)), n};}
  void *getBytesNoCopy() {return p;}
  uint64_t getPhysicalSegment(uint64_t, IOByteCount *run, int) {*run = n; return uint64_t(uintptr_t(p));}
};
struct IOStorageCompletion {void *target; void (*action)(void *, void *, IOReturn, uint64_t); void *parameter;};
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
static UfsRootDiagnostics gRootDiagnostic;
static struct {uintptr_t hc = 0; uint8_t *virt; uint64_t phys, blocks; IOLock *lock; std::atomic<bool> ready{true}, poisoned{false}; bool writable = true;} gHost;
// A window in pieces of 7 blocks which lie 16 apart, in falling order.
struct RootDiskWindow {
  uint64_t first, size;
  uint64_t locate(uint64_t at, uint64_t *run) const {
    const uint64_t block = at / 4096, piece = block / 7;
    *run = (7 - block % 7) * 4096 - at % 4096;
    if (*run > size - at) *run = size - at;
    return (first + (size / 4096 / 7 - piece) * 16 + block % 7) * 4096 + at % 4096;
  }
};
// ---- the device
static std::vector<uint8_t> disk, flash;              // what a read returns; what survives a power cut
static std::set<uint64_t> cached;
static std::mutex media;
static std::atomic<uint32_t> doorbell{0}, status{0};
static std::atomic<uint64_t> badLba{~0ULL}, stuckLba{~0ULL};
static std::atomic<unsigned> outside{0}, atOnce{0}, most{0}, busyAnswers{0};
static std::atomic<bool> refuse{false};
static std::set<uint64_t> allowed;
static uint32_t be(const uint8_t *p) {return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];}
static void serve(unsigned tag) {
  uint32_t utrd[8]; memcpy(utrd, gHost.virt + tag * 32, 32);
  uint8_t *ucd = reinterpret_cast<uint8_t *>(uint64_t(utrd[5]) << 32 | utrd[4]), *rsp = ucd + (utrd[6] >> 16) * 4;
  uint32_t prd[4]; memcpy(prd, ucd + (utrd[7] >> 16) * 4, 16);
  uint8_t *data = reinterpret_cast<uint8_t *>(uint64_t(prd[1]) << 32 | prd[0]);
  static thread_local std::minstd_rand dice{std::random_device{}()};
  const uint8_t op = ucd[16]; const uint64_t lba = be(ucd + 18); const uint32_t blocks = uint32_t(ucd[23]) << 8 | ucd[24];
  if (op != 0x35 && lba <= stuckLba && stuckLba < lba + blocks) return;
  std::this_thread::sleep_for(std::chrono::microseconds(dice() % 80));
  memset(rsp, 0, 64); rsp[0] = 0x21; rsp[3] = ucd[3];
  const bool sick = op != 0x35 && lba <= badLba && badLba < lba + blocks;
  if (sick || (refuse && dice() % 8 == 0)) {rsp[7] = sick ? 2 : 8; ++busyAnswers;}
  else {
    std::lock_guard<std::mutex> hold(media);
    if (op == 0x35) {for (uint64_t b : cached) memcpy(&flash[b * 4096], &disk[b * 4096], 4096); cached.clear();}
    else {
      assert(prd[3] + 1 == blocks * 4096 && be(ucd + 12) == blocks * 4096 && (lba + blocks) * 4096 <= disk.size());
      if (op == 0x28) memcpy(data, &disk[lba * 4096], blocks * 4096);
      else {
        assert(op == 0x2a);
        for (uint64_t b = lba; b < lba + blocks; ++b) if (!allowed.count(b)) ++outside;
        memcpy(&disk[lba * 4096], data, blocks * 4096);
        if (ucd[17] & 8) memcpy(&flash[lba * 4096], data, blocks * 4096);
        else for (uint64_t b = lba; b < lba + blocks; ++b) cached.insert(b);
      }
    }
  }
  std::atomic_thread_fence(std::memory_order_release);
  __atomic_store_n(reinterpret_cast<uint32_t *>(gHost.virt + tag * 32 + 8), 0U, __ATOMIC_RELEASE);
  doorbell &= ~(1U << tag);
}
static uint32_t read32(uintptr_t, unsigned at) {return at == 0x58 ? doorbell.load() : at == 0x20 ? status.load() : 0;}
static void hostWrite(unsigned at, uint32_t value) {
  if (at != 0x58) return;
  assert(!(doorbell & value) && !(value & (value - 1)));
  if (value == 1) assert(!doorbell);                                   // slot 0 runs alone
  doorbell |= value;
  std::thread([value] {const unsigned n = ++atOnce; unsigned m = most; while (n > m && !most.compare_exchange_weak(m, n)) {}
    serve(__builtin_ctz(value)); --atOnce;}).detach();
}
static void cacheCivac(const void *, size_t) {}
static void cacheInvalidate(const void *, size_t) {}
static IOReturn recordTransport(IOReturn result, uint32_t) {return result;}
static std::atomic<unsigned> failures{0};
static bool transportFailure(const char *) {++failures; return false;}
#include "RootCommands.h"
#include "UfsQueue.h"
// ---- the test
static RootDiskWindow window{64, 7 * 4096 * 300};
static std::atomic<int> open_{0}, errors{0};
static void finished(void *, void *p, IOReturn r, uint64_t bytes) {if (r) {++errors; assert(!bytes);} if (p) *static_cast<std::atomic<int> *>(p) = r ? -1 : 1; --open_;}
static IOReturn io(IOMemoryDescriptor &b, uint64_t block, bool write, bool fua, std::atomic<int> *flag = nullptr) {
  ++open_; return queueReadWrite(window, &b, block * 4096, b.data.size(), write, fua, {nullptr, finished, flag});
}
static void wait() {while (open_) std::this_thread::yield();}
static void user(unsigned me, unsigned rounds) {
  std::minstd_rand dice(me + 1);
  const uint64_t base = me * 500, span = 500;                          // each user its own blocks
  std::vector<uint8_t> want(span * 4096);
  for (unsigned round = 0; round < rounds; ++round) {
    std::vector<IOMemoryDescriptor> buffers(6);
    std::vector<std::atomic<int>> flag(6);
    std::vector<uint64_t> at(6);
    for (unsigned i = 0; i < 6; ++i) {                                 // six at once that do not overlap
      const uint64_t n = 1 + dice() % 80; at[i] = i * 83 + dice() % (83 - n + 1 > 0 ? 83 - n + 1 : 1);
      buffers[i].data.resize(n * 4096);
      for (auto &b : buffers[i].data) b = uint8_t(dice() >> 5);
      memcpy(&want[at[i] * 4096], buffers[i].data.data(), n * 4096);
      assert(io(buffers[i], base + at[i], true, false, &flag[i]) == kIOReturnSuccess);
    }
    for (auto &f : flag) while (!f) std::this_thread::yield();
    if (round % 3 == 0) {
      assert(queueSync() == kIOReturnSuccess);
      std::lock_guard<std::mutex> hold(media);
      for (unsigned i = 0; i < 6; ++i) for (uint64_t b = 0; b < buffers[i].data.size() / 4096; ++b) {
        uint64_t run; const uint64_t where = window.locate((base + at[i] + b) * 4096, &run);
        assert(!memcmp(&flash[where], &want[(at[i] + b) * 4096], 4096));
      }
    }
    for (unsigned i = 0; i < 6; ++i) {
      IOMemoryDescriptor back; back.data.resize(buffers[i].data.size()); std::atomic<int> f{0};
      io(back, base + at[i], false, false, &f); while (!f) std::this_thread::yield();
      assert(f == 1 && back.data == buffers[i].data);
    }
    if (round % 5 == 0) {                                              // one block alone, as the partial-block path does
      uint8_t block[4096]; uint64_t run; const uint64_t where = window.locate((base + at[0]) * 4096, &run);
      assert(hostRead4k(0, where / 4096, 1, block) == kIOReturnSuccess && !memcmp(block, &want[at[0] * 4096], 4096));
    }
  }
}
static IOMemoryDescriptor chainBuffer; static std::atomic<int> chain{0};
static void chained(void *, void *, IOReturn r, uint64_t) {             // a completion that starts I/O and needs slot 0
  assert(!r);
  uint8_t block[4096]; assert(hostRead4k(0, 64, 1, block) == kIOReturnSuccess && queueSync() == kIOReturnSuccess);
  if (++chain < 40) queueReadWrite(window, &chainBuffer, 2100 * 4096 - 200 * 4096, chainBuffer.data.size(), false, false, {nullptr, chained, nullptr});
}
int main() {
  gHost.blocks = 6000; disk.resize(gHost.blocks * 4096); flash.resize(disk.size());
  for (size_t i = 0; i < disk.size(); ++i) disk[i] = uint8_t(i * 7 + i / 4096);
  for (uint64_t b = 0; b < window.size / 4096; ++b) {uint64_t run; allowed.insert(window.locate(b * 4096, &run) / 4096);}
  gHost.virt = static_cast<uint8_t *>(aligned_alloc(4096, kDmaBytes + 4096 - kDmaBytes % 4096)); gHost.phys = uint64_t(uintptr_t(gHost.virt)); gHost.lock = new IOLock;
  memset(gHost.virt, 0, kDmaBytes);
  gRootDiagnostic.cap = 8; assert(!queueStart(64)); hostLock(); hostUnlock();   // too few slots: stays off
  gRootDiagnostic.cap = 0x0100001f;
  assert(queueStart(64) && gQueue.on && gQueue.commands == kQueueSlots);
  chainBuffer.data.resize(200 * 4096);
  std::vector<std::thread> users;
  for (unsigned i = 0; i < 3; ++i) users.emplace_back(user, i, 40);
  queueReadWrite(window, &chainBuffer, 1900 * 4096, chainBuffer.data.size(), false, false, {nullptr, chained, nullptr});
  for (auto &t : users) t.join();
  while (chain < 40) std::this_thread::yield();
  assert(most > 4 && !outside && !errors && gQueue.peak <= kQueueSlots);
  { // past the end: refused, nothing written
    IOMemoryDescriptor b; b.data.resize(8 * 4096); std::atomic<int> f{0};
    io(b, window.size / 4096 - 4, true, true, &f); wait(); assert(f == -1 && gHost.ready && !outside); errors = 0;
  }
  refuse = true; users.clear();                                        // BUSY now and then: sent again
  for (unsigned i = 0; i < 2; ++i) users.emplace_back(user, i, 4);
  for (auto &t : users) t.join();
  refuse = false; wait(); assert(busyAnswers); errors = 0;
  { // one bad block fails its request only
    uint64_t run; badLba = window.locate(40 * 4096, &run) / 4096;
    IOMemoryDescriptor b, c; b.data.resize(4096); c.data.resize(4096); std::atomic<int> f{0}, g{0};
    io(b, 40, false, false, &f); io(c, 41, false, false, &g); wait();
    uint8_t block[4096];
    assert(f == -1 && g == 1 && gHost.ready && hostRead4k(0, badLba, 1, block) == kIOReturnNotReady && gHost.ready);
    badLba = ~0ULL; f = 0; io(b, 40, false, false, &f); wait(); assert(f == 1);
  }
  { // a command that never ends: everything waiting is told, and nothing is sent any more
    uint64_t run; stuckLba = window.locate(50 * 4096, &run) / 4096; errors = 0;
    IOMemoryDescriptor b, c; b.data.resize(4096); c.data.resize(4096); std::atomic<int> f{0}, g{0};
    io(b, 50, true, false, &f);
    std::thread flush([] {assert(queueSync() != kIOReturnSuccess);});
    flush.join(); wait();
    assert(f == -1 && gHost.poisoned && !gHost.ready);
    io(c, 51, false, false, &g); wait(); assert(g == -1);
    uint8_t block[4096]; assert(hostRead4k(0, 64, 1, block) != kIOReturnSuccess);
    while (!failures) std::this_thread::yield();
    assert(failures == 1);
  }
  fflush(nullptr); _Exit(0);
}
'''
with tempfile.TemporaryDirectory() as work:
    cpp, exe = Path(work) / 't.cpp', Path(work) / 't'
    cpp.write_text(SOURCE)
    for sanitizer in ('address,undefined', 'thread'):
        subprocess.run(['clang++', '-std=gnu++17', '-O1', '-g', '-w', '-pthread', '-fsanitize=' + sanitizer,
                        '-fno-sanitize-recover=undefined' if sanitizer != 'thread' else '-g', f'-I{DRIVERS}', cpp, '-o', exe], check=True)
        subprocess.run([exe], check=True, timeout=120)
print('ok')
