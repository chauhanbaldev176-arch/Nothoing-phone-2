// SPDX-License-Identifier: BSD-2-Clause-Patent
// The iOS driver's own command code (drivers/NativeUfs) without a kernel around it: one command at a time, reads only. Included by menu.cpp.
#ifdef MENU_TEST
const char *gStep = nullptr;
void storageNote() {}
bool storageStart() {return true;}                       // the test's storage: a file in memory
bool storageRead(uint64_t lba, uint32_t blocks, uint64_t to) {
  memcpy(reinterpret_cast<void *>(to), reinterpret_cast<const void *>(0x100000000 + lba * 4096), uint64_t(blocks) * 4096);
  return true;
}
void storageStop() {}
#else
using IOReturn = int;
enum : IOReturn {kIOReturnSuccess, kIOReturnError, kIOReturnBadArgument, kIOReturnNotReady, kIOReturnBusy, kIOReturnTimeout, kIOReturnIOError, kIOReturnUnsupported,
                 kIOReturnNoSpace, kIOReturnNotWritable, kIOReturnUnderrun, kIOReturnOverrun, kIOReturnNotPermitted, kIOReturnDeviceError};
enum : uint32_t {kMicrosecondScale = 1, kMillisecondScale = 1000};
uint64_t mach_absolute_time() {return ticks();}
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *end) {*end = ticks() + uint64_t(n) * scale * hz() / 1000000;}
void IODelay(uint32_t us) {waitUs(us);}
void IOSleep(uint32_t ms) {waitUs(uint64_t(ms) * 1000);}
struct UfsHost {uintptr_t hc = 0, smmu = 0, cb = 0; uint8_t *virt = nullptr; uint64_t phys = 0, blocks = 0; bool ready = false, poisoned = false, writable = false; void *lock = nullptr;};
UfsHost gHost;
void hostLock() {}
void hostUnlock() {}
void IOLockLock(void *) {}
void IOLockUnlock(void *) {}
uint32_t read32(uintptr_t base, unsigned offset) {return *reinterpret_cast<volatile uint32_t *>(base + offset);}
void write32(uintptr_t base, unsigned offset, uint32_t v) {
  __asm__ volatile("dsb sy" ::: "memory"); *reinterpret_cast<volatile uint32_t *>(base + offset) = v; __asm__ volatile("dsb sy" ::: "memory");
}
void hostWrite(unsigned offset, uint32_t v) {write32(gHost.hc, offset, v);}
void cacheCivac(const void *, size_t) {__asm__ volatile("dsb sy" ::: "memory");}        // the data cache is off
void cacheInvalidate(const void *, size_t) {__asm__ volatile("dsb sy" ::: "memory");}
// As RootTransportLayout.h, but the data goes straight to its place: its offset from the request list changes with every read.
enum : uint32_t {kUcdOffset = 4096, kRspOffset = 512, kPrdtOffset = 1024, kDataMax = 131072, kDmaBytes = 16384};
uint64_t kDataOffset = 8192;
IOReturn recordTransport(IOReturn result, uint32_t) {return result;}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "../../drivers/NativeUfs/RootDiagnostics.h"
UfsRootDiagnostics gRootDiagnostic;
#include "../../drivers/NativeUfs/TransferPoll.h"
#include "../../drivers/NativeUfs/SmmuTakeover.h"
#include "../../drivers/NativeUfs/RootQueue.h"
#include "../../drivers/NativeUfs/RootCommands.h"
#pragma clang diagnostic pop

// Why iOS could not be read, for Android's /sys/fs/pstore/console-ramoops-0: the restart keeps that memory (patches/xnu-ios27/diting-ramoops-console.patch).
const char *gStep = nullptr;
void storageNote() {
  constexpr uint64_t kNote = 0x85400000, kRoom = 4000;
  auto *to = reinterpret_cast<volatile uint8_t *>(kNote + 12);
  uint32_t n = 0;
  auto put = [&](const char *s) {while (*s && n < kRoom) to[n++] = uint8_t(*s++);};
  auto hex = [&](const char *name, uint64_t v) {
    put(" "); put(name); put("=");
    bool on = false;
    for (int i = 60; i >= 0; i -= 4) if ((on |= (v >> i & 15) || !i) && n < kRoom) to[n++] = uint8_t("0123456789abcdef"[v >> i & 15]);
  };
  put("PONG MENU: storage stopped at: "); put(gStep);
  put("\ncommand"); hex("n", gRootDiagnostic.command); hex("type", gRootDiagnostic.type); hex("op", gRootDiagnostic.opcode); hex("ocs", gRootDiagnostic.ocs);
  hex("polls", gRootDiagnostic.polls); hex("db", gRootDiagnostic.dbSeen); hex("is", gRootDiagnostic.isSeen); hex("rsp", gRootDiagnostic.response);
  hex("dma", gHost.phys); hex("to", gHost.phys + kDataOffset); hex("blocks", gHost.blocks);
  hex("lba", gRootDiagnostic.lba); hex("scsi", gRootDiagnostic.scsi); hex("sense", gRootDiagnostic.sense); hex("protocol", gRootDiagnostic.protocol);
  hex("tree", entry[0]); hex("size", be32(reinterpret_cast<const uint8_t *>(entry[0]) + 4));
  put("\nclocks");
  for (const uint16_t list[] = {0x04, 0x18, 0x20, 0x24, 0x28, 0xc0, 0x64, 0x6c, 0xa4, 0xd4}; unsigned at : list) hex("", read32(0x00187000, at));
  if (gStep[0] != '-') {                                 // the controller answers only with its clocks on
    put("\nhost");
    for (const uint16_t list[] = {0x00, 0x08, 0x20, 0x24, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x50, 0x54, 0x58, 0x60, 0x78}; unsigned at : list) {hex("", at); hex("", read32(gHost.hc, at));}
  }
  put("\nsmmu");
  for (const uint16_t list[] = {0x00, 0x20, 0x24, 0x28, 0x48, 0x50}; unsigned at : list) hex("", read32(gHost.smmu, at));
  for (unsigned i = 0; i < 128; ++i) {
    const uint32_t smr = read32(gHost.smmu, 0x800 + 4 * i), s2cr = read32(gHost.smmu, 0xc00 + 4 * i);
    if (!(smr >> 31) || ((smr ^ 0xe0) & 0xffff & ~(smr >> 16 & 0x7fff))) continue;
    hex("slot", i); hex("smr", smr); hex("s2cr", s2cr);
    if (!(s2cr >> 16 & 3)) hex("sctlr", read32(gHost.smmu, ((2u << (read32(gHost.smmu, 0x24) >> 28 & 7)) + (s2cr & 255)) * 4096));
  }
  put("\n");
  auto *head = reinterpret_cast<volatile uint32_t *>(kNote);
  head[0] = 0x43474244; head[1] = n; head[2] = n;
  __asm__ volatile("dsb sy");
}

// The steps of hostBringUp() in DitingUfsTransport.cpp.
bool storageStart() {
  gHost.hc = 0x01d84000; gHost.smmu = 0x15000000;
  gHost.phys = reinterpret_cast<uint64_t>(image_start) + 0x210000;       // 64 KiB behind the scratch block
  gHost.virt = reinterpret_cast<uint8_t *>(gHost.phys);
  memset(gHost.virt, 0, kDmaBytes);
  gStep = "- clocks";
  const uint32_t power0 = read32(0x00187000, 0x04), axi = read32(0x00187000, 0x18), ahb = read32(0x00187000, 0x20), bus = read32(0x00187000, 0xd4);
  if (!(power0 >> 31) || !(axi & ahb & bus & 1)) return false;
  gStep = "stop queue";
  if (!hostStopQueue(&gStep)) return false;
  gStep = "smmu plan";
  auto read = [](unsigned offset) {return read32(gHost.smmu, offset);};
  // The whole low 4 GiB may be a target here; it is a bypass, so only the address width counts.
  const UfsSmmuPlan plan = planUfsSmmu(0xe0, gHost.phys, kDmaBytes, read, 78, 120);
  if ((gStep = plan.error)) return false;
  if ((gStep = configureUfsSmmu(plan, 0xe0, read, [](unsigned offset, uint32_t v) {write32(gHost.smmu, offset, v);}))) return false;
  if (!hostStartQueue(&gStep)) return false;
  gStep = "nop";
  if (hostNop() != kIOReturnSuccess) return false;
  gStep = "power mode";
  uint32_t power = 0, scsi = 0;
  if (hostQueryRead(3, 2, &power) != kIOReturnSuccess) return false;
  if ((power & 0xff) != 0x11) {
    gStep = "wake";
    const uint8_t wake[6] = {0x1b, 0, 0, 0, 0x10, 0};
    if (hostScsi(0xd0, wake, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) return false;
    IOSleep(50);
  }
  gStep = "unit ready";
  for (unsigned i = 0; i < 20 && !gHost.poisoned && !gHost.ready; ++i) {
    const uint8_t ready[6] = {};
    if (hostScsi(0, ready, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) gHost.ready = true; else IOSleep(10);
  }
  gStep = "capacity";
  const uint8_t capacity[10] = {0x25};
  if (!gHost.ready || hostScsi(0, capacity, 10, true, 8, 200000, &scsi) != kIOReturnSuccess || loadBe32(gHost.virt + kDataOffset + 4) != 4096) return false;
  gHost.blocks = uint64_t(loadBe32(gHost.virt + kDataOffset)) + 1;
  gStep = "read";
  return true;
}
bool storageRead(uint64_t lba, uint32_t blocks, uint64_t to) {
  if (!gHost.ready || !blocks || blocks > kDataMax / 4096 || lba + blocks > gHost.blocks) return false;
  kDataOffset = to - gHost.phys;                         // may be below: the sum wraps back
  return hostRead4kLocked(0, lba, blocks) == kIOReturnSuccess;
}
void storageStop() {const char *why = nullptr; (void)hostStopQueue(&why); hostWrite(0x60, 1);}
#endif
