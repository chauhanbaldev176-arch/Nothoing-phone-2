// SPDX-License-Identifier: BSD-2-Clause-Patent
// Diting/SM8475 UFS transport. Writes are boot-arg gated and limited to the
// declared SHNGROOT windows, including the independent persistent APFS Data.
// Shared queue/protocol code derives
// from Sheng; board addresses and stream ID come from Diting's live DT.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOBSD.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/IOLib.h>
#include <vm/vm_kern.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSString.h>
#include <libkern/OSKextLib.h>
#include <libkern/crypto/sha2.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <sys/types.h>
#include "../DitingProbe.h"
// Power/USB/WLAN share the Apps SMMU. UFS also builds without that optional
// aggregate, so weak imports retain the single-owner storage-only profile.
extern "C" bool diting_smmu_lease_lock(void) __attribute__((weak_import));
extern "C" void diting_smmu_lease_unlock(void) __attribute__((weak_import));

namespace {
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
#include "SmmuTakeover.h"
static UfsRootDiagnostics gRootDiagnostic;
struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc = 0, smmu = 0, cb = 0;
  IOBufferMemoryDescriptor *dma = nullptr;
  uint8_t *virt = nullptr;
  uint64_t phys = 0, blocks = 0;
  IOLock *lock = nullptr;
  bool ready = false, poisoned = false;
  bool writable = false;
};
static UfsHost gHost;
static uint64_t gLogUserdataFirst, gLogUserdataLast;
static uint32_t gWifiUfsReady;
static bool gTransportAttempted;
enum : uint64_t { kRootLogicalBlock = 512 };
#include "UserdataGeometry.h"
#include "PongExtents.h"
static PongMap gPongMap;       // count == 0: no map, windows come from SHNGROOT
struct RootDiskWindow {
  const char *name;
  const char *product;
  const char *signature;
  unsigned signatureOffset;
  uint64_t baseByte;   // of the first piece when mapped
  uint64_t size;
  uint32_t mapped;     // 1 + window number in gPongMap, 0 for one contiguous window
  // Byte on the LUN of a byte of the window, and how many bytes follow it there without a break.
  uint64_t locate(uint64_t at, uint64_t *run) const {
    if (!mapped) {*run = at < size ? size - at : 0; return baseByte + at;}
    uint64_t blocks = 0;
    const uint64_t lba = pongLocate(&gPongMap, mapped - 1, at / 4096, &blocks);
    *run = blocks ? blocks * 4096 - (at & 4095) : 0;
    return lba * 4096 + (at & 4095);
  }
};
static RootDiskWindow gRootWindows[3];
static unsigned gRootWindowCount;
static uint32_t read32(uintptr_t base, unsigned offset) {
  return *reinterpret_cast<volatile uint32_t *>(base + offset);
}
static void write32(uintptr_t base, unsigned offset, uint32_t value) {
  __asm__ volatile("dsb sy" ::: "memory");
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
  __asm__ volatile("dsb sy" ::: "memory");
}
static uintptr_t mapPhys(uint64_t base, uint64_t size, OSSharedPtr<IOMemoryMap> &keep) {
  OSSharedPtr<IOMemoryDescriptor> memory(IOMemoryDescriptor::withPhysicalAddress(base, size, kIODirectionInOut), OSNoRetain);
  if (memory) keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  return keep ? keep->getVirtualAddress() : 0;
}
static IOReturn recordTransport(IOReturn result, uint32_t ocs) {
  gRootDiagnostic.result = static_cast<uint32_t>(result); gRootDiagnostic.ocs = ocs;
  gRootDiagnostic.hcs = read32(gHost.hc, 0x30);
  gRootDiagnostic.hce = read32(gHost.hc, 0x34);
  gRootDiagnostic.doorbell = read32(gHost.hc, 0x58);
  gRootDiagnostic.interrupt = read32(gHost.hc, 0x20);
  gRootDiagnostic.list = uint64_t(read32(gHost.hc, 0x50)) | (uint64_t(read32(gHost.hc, 0x54)) << 32);
  gRootDiagnostic.runStop = read32(gHost.hc, 0x60);
  gRootDiagnostic.ahit = read32(gHost.hc, 0x18);
  for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32(gHost.hc, 0x38 + i * 4);
  if (gHost.smmu && gHost.cb) {
    gRootDiagnostic.gfsr = read32(gHost.smmu, 0x48);
    gRootDiagnostic.gsyn = read32(gHost.smmu, 0x54);
    gRootDiagnostic.fsr = read32(gHost.cb, 0x58);
    gRootDiagnostic.fsyn = read32(gHost.cb, 0x68);
    gRootDiagnostic.far = uint64_t(read32(gHost.cb, 0x60)) | (uint64_t(read32(gHost.cb, 0x64)) << 32);
  }
  return result;
}
static void cacheCivac(const void *start, size_t size) {
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + size;
  for (uintptr_t at = reinterpret_cast<uintptr_t>(start) & ~uintptr_t(63); at < end; at += 64)
    __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static void cacheInvalidate(const void *start, size_t size) {
  __asm__ volatile("dsb sy" ::: "memory");
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + size;
  for (uintptr_t at = reinterpret_cast<uintptr_t>(start); at < end; at += 64)
    __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static void hostWrite(unsigned offset, uint32_t value) { write32(gHost.hc, offset, value); }
#include "RootQueue.h"
#include "RootCommands.h"
#include "RootLayout.h"
#include "PongEfsRead.h"

static bool transportFailure(const char *why) {
  gHost.ready = false;
  // No panic, reset, retry or DMA release after a timeout. The controller
  // may still own the allocation. Preserve evidence and let BSD continue.
  char text[2400];
  formatUfsRootDiagnostics(text, sizeof(text), gRootDiagnostic, why, "DITING_UFS TRANSPORT");
  IOLog("%s\nDITING_UFS: no media published; continue boot\n", text);
  // The panic screen cannot show these lines and this kernel has no other console,
  // so with diting_ufs_stall=1 hold the CPU so the last console lines on the panel are the
  // transport report and can be photographed. Off by default.
  { uint32_t stall = 0;
    if (PE_parse_boot_argn("diting_ufs_stall", &stall, sizeof(stall)) && stall) {
      IOLog("DITING_UFS: stalled for capture; the line above is the transport state\n");
      for (;;) IOSleep(1000);
    } }
  DitingProbeRecord(4, "ufs-transport", DitingProbeFail, why, gRootDiagnostic.result);
  snprintf(text, sizeof(text), "stage=%s op=%x ocs=%x scsi=%x protocol=%u", gRootDiagnostic.stage,
           gRootDiagnostic.opcode, gRootDiagnostic.ocs, gRootDiagnostic.scsi, gRootDiagnostic.protocol);
  DitingProbeRecord(5, "ufs-command", DitingProbeFail, text, gRootDiagnostic.dma);
  snprintf(text, sizeof(text), "hcs=%x db=%x is=%x fsr=%x syn=%x", gRootDiagnostic.hcs,
           gRootDiagnostic.doorbell, gRootDiagnostic.interrupt, gRootDiagnostic.fsr, gRootDiagnostic.fsyn);
  DitingProbeRecord(6, "ufs-hardware", DitingProbeFail, text, gRootDiagnostic.far);
  return false;
}
#include "UfsQueue.h"

// Boot option pong_ufs, default 0 (one command at a time, every write FUA). Bits: 1 several commands at once,
// 2 with 1: writes may stay in the device's cache until iOS flushes it, as on any phone, 4 WriteBooster on,
// 8 log the link's speed.
static void hostTune() {
  uint32_t wanted = 0;
  if (!PE_parse_boot_argn("pong_ufs", &wanted, sizeof(wanted)) || !wanted || !gPongMap.count) return;
  if (wanted & 8)
    IOLog("DITING_UFS: link gear tx=%d rx=%d lanes tx=%d rx=%d power=%x series=%d\n", hostLinkRead(0x1568), hostLinkRead(0x1583),
          hostLinkRead(0x1560), hostLinkRead(0x1580), hostLinkRead(0x1571), hostLinkRead(0x156a));
  if (wanted & 4) {
    uint32_t before = 9, after = 9;
    if (hostQueryRead(5, 0x0e, &before) == kIOReturnSuccess && !(before & 1)) {
      hostSetFlag(0x0e);
      hostSetFlag(0x10);
    }
    if (gHost.ready) hostQueryRead(5, 0x0e, &after);
    IOLog("DITING_UFS: WriteBooster flag before=%u after=%u (9: the device has none)\n", before, after);
  }
  if ((wanted & 1) && gHost.ready) {
    uint64_t run = 0;
    const bool on = queueStart(pongLocate(&gPongMap, 0, 0, &run));
    gQueue.cached = on && (wanted & 2);
    IOLog("DITING_UFS: queue of %u %s, writes %s\n", kQueueSlots, on ? "on" : "not used", gQueue.cached ? "cached" : "FUA");
  }
}

static bool hostBringUp() {
  uint32_t requestWrites = 0;
  gHost.writable = PE_parse_boot_argn("diting_ufs_readwrite", &requestWrites, sizeof(requestWrites)) &&
      requestWrites == 1;
#ifdef PONG_ALLOW_UFS_WRITES
  if (!gPongMap.count) gHost.writable = false;   // pong writes only inside its own pinned files
  IOLog("DITING_UFS: pong storage build, map pieces=%u\n", gPongMap.count);
#else
  gHost.writable = false;
#endif
  IOLog("DITING_UFS: storage write path %s by diting_ufs_readwrite boot-arg\n",
        gHost.writable ? "enabled" : "disabled");
  gRootDiagnostic.stage = "controller map";
  gHost.hc = mapPhys(0x01d84000, 0x3000, gHost.hcMap);
  if (!gHost.hc) return transportFailure("controller map");
  gRootDiagnostic.cap = read32(gHost.hc, 0);
  gRootDiagnostic.version = read32(gHost.hc, 8);
  recordTransport(kIOReturnNotReady, 15);
  gRootDiagnostic.stage = "DMA allocation";
  gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
    IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone), kDmaBytes, 4096);
  gHost.lock = IOLockAlloc();
  if (!gHost.dma || !gHost.lock) return transportFailure("DMA allocation");
  gHost.virt = static_cast<uint8_t *>(gHost.dma->getBytesNoCopy());
  IOByteCount contiguous = 0;
  gHost.phys = gHost.dma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  gRootDiagnostic.dma = gHost.phys; gRootDiagnostic.contiguous = contiguous;
  if (!gHost.virt || !gHost.phys || (gHost.phys & 4095) || contiguous < kDmaBytes ||
      (!(gRootDiagnostic.cap & 0x01000000) && gHost.phys + kDmaBytes > 0x100000000ULL))
    return transportFailure("DMA address/contiguity");
  bzero(gHost.virt, kDmaBytes); cacheCivac(gHost.virt, kDmaBytes);
  gRootDiagnostic.stage = "quiesce firmware queue";
  const char *why = nullptr;
  if (!hostStopQueue(&why)) return transportFailure(why);
  {
  // Select and publish a bank atomically against every optional Apps-SMMU
  // consumer. A private UFS queue lock does not protect this global table.
  struct Lease {
    bool held = false;
    ~Lease() { if (held) diting_smmu_lease_unlock(); }
  } lease;
  if (diting_smmu_lease_lock && diting_smmu_lease_unlock) {
    lease.held = diting_smmu_lease_lock();
    if (!lease.held) return transportFailure("Apps SMMU lease unavailable");
  }
  gRootDiagnostic.stage = "SMMU plan";
  gHost.smmu = mapPhys(0x15000000, 0x100000, gHost.smmuMap);
  if (!gHost.smmu) return transportFailure("SMMU map");
  auto read = [](unsigned offset) { return read32(gHost.smmu, offset); };
  UfsSmmuPlan plan = planUfsSmmu(0xe0, gHost.phys, kDmaBytes, read, 78, 120);
  gRootDiagnostic.smmuId1 = read(0x24); gRootDiagnostic.smmuId2 = read(0x28);
  gRootDiagnostic.smmuSlot = plan.slot; gRootDiagnostic.smr = plan.smr; gRootDiagnostic.s2cr = plan.s2cr;
  unsigned rawBanks = gRootDiagnostic.smmuId1 & 255, rawGroups = read(0x20) & 255;
  IOLog("DITING_UFS: SMMU id0=%08x id1=%08x id2=%08x HW banks=%u groups=%u effective banks=%u groups=%u\n",
        read(0x20), gRootDiagnostic.smmuId1, gRootDiagnostic.smmuId2, rawBanks, rawGroups,
        rawBanks < 78 ? rawBanks : 78, rawGroups < 120 ? rawGroups : 120);
  if (plan.error) return transportFailure(plan.error);
  IOLog("DITING_UFS: SID e0 slot=%u firmware-bank=%u target-bank=%u action=%s\n",
        plan.slot, plan.previousBank, plan.bank,
        plan.migrate ? "migrate exact firmware mapping" : plan.reuse ? "reuse bypass" : "install exact mapping");
  gHost.cb = gHost.smmu + (plan.pages + plan.bank) * 4096;
  gRootDiagnostic.stage = "SMMU stream configuration";
  why = configureUfsSmmu(plan, 0xe0, read, [](unsigned offset, uint32_t value) { write32(gHost.smmu, offset, value); });
  gRootDiagnostic.smr = read(0x800 + 4 * plan.slot); gRootDiagnostic.s2cr = read(0xc00 + 4 * plan.slot);
  gRootDiagnostic.cbar = read(0x1000 + 4 * plan.bank); gRootDiagnostic.cba2r = read(0x1800 + 4 * plan.bank);
  gRootDiagnostic.sctlr = read32(gHost.cb, 0);
  if (why) return transportFailure(why);
  } // Release before queue commands or storage readiness notifications.
  gRootDiagnostic.stage = "request list start";
  if (!hostStartQueue(&why)) return transportFailure(why);
  gRootDiagnostic.stage = "NOP OUT";
  if (hostNop() != kIOReturnSuccess) return transportFailure("NOP OUT");
  uint32_t power = 0, scsi = 0;
  gRootDiagnostic.stage = "power mode query";
  if (hostQueryRead(3, 2, &power) != kIOReturnSuccess) return transportFailure("power mode query");
  gRootDiagnostic.power = power;
  if ((power & 0xff) != 0x11) {
    gRootDiagnostic.stage = "wake device";
    uint8_t ssu[6] = {0x1b, 0, 0, 0, 0x10, 0};
    if (hostScsi(0xd0, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) return transportFailure("START STOP UNIT");
    IOSleep(50);
  }
  gRootDiagnostic.stage = "LUN 0 ready";
  for (unsigned attempt = 0; attempt < 20 && !gHost.poisoned; ++attempt) {
    uint8_t tur[6] = {};
    if (hostScsi(0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) { gHost.ready = true; break; }
    IOSleep(10);
  }
  if (!gHost.ready) return transportFailure("LUN 0 not ready");
  gRootDiagnostic.stage = "READ CAPACITY";
  uint8_t capacity[10] = {0x25};
  if (hostScsi(0, capacity, 10, true, 8, 200000, &scsi) != kIOReturnSuccess) return transportFailure("READ CAPACITY");
  uint32_t last = loadBe32(gHost.virt + kDataOffset), blockSize = loadBe32(gHost.virt + kDataOffset + 4);
  if (!last || last == 0xffffffff || blockSize != 4096) return transportFailure("unsupported LUN geometry");
  gHost.blocks = uint64_t(last) + 1;
  IOLog("DITING_UFS: transport ready LUN=0 block=4096 blocks=%llu; WRITE(10) FUA=%s; writes stay inside declared SHNGROOT windows\n",
        gHost.blocks, gHost.writable ? "enabled" : "disabled");
  __atomic_store_n(&gWifiUfsReady,1,__ATOMIC_RELEASE);
  return true;
}
}

class DitingUfsBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors(DitingUfsBlock)
  uint8_t *bounce = nullptr;
  bool online = false;
  RootDiskWindow window = {};
public:
  bool init(OSDictionary *properties, const RootDiskWindow &selected);
  bool start(IOService *provider) override;
  void free() override;
  IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia(UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
  char *getVendorString() override { return const_cast<char *>("Diting"); }
  char *getProductString() override { return const_cast<char *>(window.product); }
  char *getRevisionString() override { return const_cast<char *>("1"); }
  char *getAdditionalDeviceInfoString() override { return const_cast<char *>(window.name); }
  IOReturn reportBlockSize(UInt64 *v) override { *v = kRootLogicalBlock; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock(UInt64 *v) override { *v = window.size / kRootLogicalBlock - 1; return kIOReturnSuccess; }
  IOReturn reportEjectability(bool *v) override { *v = false; return kIOReturnSuccess; }
  IOReturn reportRemovability(bool *v) override { *v = false; return kIOReturnSuccess; }
  bool windowWritable() const {
#if defined(XNU_DITING_IOS27_RO_SYSTEM) && XNU_DITING_IOS27_RO_SYSTEM
    if (strcmp(window.name, "Data") != 0) return false;
#endif
    return gHost.writable && !(window.baseByte & 4095) && !(window.size & 4095);
  }
  IOReturn reportWriteProtection(bool *v) override {
    *v = !windowWritable();
    return kIOReturnSuccess;
  }
  IOReturn reportMediaState(bool *v, bool *changed) override { *v = online && gHost.ready; if (changed) *changed = false; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache() override { return gQueue.on ? queueSync() : hostSyncCache(); }
  IOReturn doSynchronize(UInt64, UInt64, IOOptionBits) override { return doSynchronizeCache(); }
  IOReturn getWriteCacheState(bool *v) override { *v = gQueue.cached; return kIOReturnSuccess; }
  IOReturn setWriteCacheState(bool) override { return kIOReturnNotWritable; }
  IOReturn doAsyncReadWrite(IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors(DitingUfsBlock, IOBlockStorageDevice)

// If an expected APFS volume is absent, list only IOMedia objects beneath the
// selected UFS window. This keeps the failure report specific to the
// SystemOS image and reveals whether the UUID, the volume, or its ancestry is
// the mismatch.
static unsigned native_diting_log_ufs_window_media(const char *windowKey) {
  OSDictionary *matching = IOService::serviceMatching("IOMedia");
  OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
  OSSafeReleaseNULL(matching);
  if (!iterator) {
    IOLog("DITING APFS: window media enumeration unavailable window=%s\n", windowKey);
    return 0;
  }

  unsigned candidates = 0;
  while (OSObject *object = iterator->getNextObject()) {
    IOService *media = OSDynamicCast(IOService, object);
    if (!media) continue;

    bool targetWindow = false;
    bool readOnlyWindow = false;
    bool writableWindow = false;
    unsigned depth = 0;
    for (IOService *provider = media; provider && depth < 64;
         provider = provider->getProvider(), ++depth) {
      DitingUfsBlock *block = OSDynamicCast(DitingUfsBlock, provider);
      if (!block) continue;
      targetWindow = block->getProperty(windowKey) == kOSBooleanTrue;
      readOnlyWindow = block->getProperty("DitingReadOnly") == kOSBooleanTrue;
      writableWindow = block->getProperty("DitingWritable") == kOSBooleanTrue;
      break;
    }
    if (!targetWindow) continue;

    ++candidates;
    OSString *uuid = OSDynamicCast(OSString, media->getProperty("UUID"));
    OSString *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));
    IOLog("DITING APFS: window media uuid=%s bsd=%s readonly=%d writable=%d depth=%u\n",
          uuid ? uuid->getCStringNoCopy() : "?",
          name ? name->getCStringNoCopy() : "?", readOnlyWindow, writableWindow, depth);
  }
  iterator->release();
  IOLog("DITING APFS: window media count=%u window=%s\n", candidates, windowKey);
  return candidates;
}

// Size of "OS", "SystemOS" or "Data"; the kernel uses it to describe the three as one container (kpi_vfs.c).
extern "C" uint64_t native_diting_ufs_window_bytes(const char *name) {
  for (unsigned i = 0; i < gRootWindowCount; ++i)
    if (!strcmp(gRootWindows[i].name, name)) return gRootWindows[i].size;
  return 0;
}

// An iPhone's flash is one disk, disk0. Settings > About > Capacity shows the "Size" property of disk0 (MobileGestalt)
// and spaceattributiond that of the disk "/" is on; here those are one of our three disks each, in no fixed order. Show
// the sum of the three as that property. Only the property: IOMedia keeps its real size and bounds for every read,
// write and ioctl.
static void publishWholeStorageSize(void) {
  uint64_t bytes = 0;
  for (unsigned i = 0; i < gRootWindowCount; ++i) bytes += gRootWindows[i].size;
  OSDictionary *matching = IOService::serviceMatching("IOMedia");
  OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
  OSSafeReleaseNULL(matching);
  if (!iterator) return;
  while (OSObject *object = iterator->getNextObject()) {
    IOService *media = OSDynamicCast(IOService, object);
    if (!media || media->getProperty(kIOMediaWholeKey) != kOSBooleanTrue) continue;
    // media, IOBlockStorageDriver, our device; an APFS container's own disk sits higher up.
    IOService *block = media->getProvider() ? media->getProvider()->getProvider() : nullptr;
    if (!OSDynamicCast(DitingUfsBlock, block)) continue;
    OSString *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));
    if (block->getProperty("DitingRootWindow") != kOSBooleanTrue && (!name || !name->isEqualTo("disk0"))) continue;
    media->setProperty(kIOMediaSizeKey, bytes, 64);
    IOLog("DITING APFS: %s shows %llu bytes of storage\n", name ? name->getCStringNoCopy() : "?", bytes);
  }
  iterator->release();
}

// Development APFS handoff: resolve a unique APFS IOMedia by its observed
// volume UUID and prove that it descends from the matching SHNGROOT UFS window.
// This is device ancestry, not cryptographic image authentication.
extern "C" int native_diting_ufs_volume_device(const char *uuid, int kind,
                                               dev_t *device, char *path, size_t pathSize) {
  if (!uuid || strlen(uuid) != 36 || !device || !path || pathSize < 8 || kind<0 || kind>2) return 0;
  const char *windowName=kind==2?"Data":kind==1?"SystemOS":"OS";
  const char *windowKey=kind==2?"DitingDataWindow":kind==1?"DitingSystemOSWindow":"DitingRootWindow";
  *device = NODEV;
  path[0] = 0;

  OSDictionary *matching = IOService::serviceMatching("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity(1);
  OSString *wanted = OSString::withCString(uuid);
  if (!matching || !properties || !wanted) {
    OSSafeReleaseNULL(wanted);
    OSSafeReleaseNULL(properties);
    OSSafeReleaseNULL(matching);
    return 0;
  }
  bool ready = properties->setObject("UUID", wanted) &&
      matching->setObject("IOPropertyMatch", properties);
  wanted->release();
  properties->release();
  OSIterator *iterator = nullptr;
  if (ready && kind) {
    IOLog("DITING APFS: wait for %s UUID %.36s, timeout=5s\n", windowName,uuid);
    auto published = IOService::waitForMatchingService(matching, 5ULL * 1000000000ULL);
    if (published) {
      IOLog("DITING APFS: %s UUID appeared; rechecking IOMedia\n",windowName);
      iterator = IOService::getMatchingServices(matching);
    } else {
      IOLog("DITING APFS: %s UUID wait timed out\n",windowName);
    }
  } else if (ready) {
    iterator = IOService::getMatchingServices(matching);
  }
  matching->release();
  if (!iterator) {
    IOLog("DITING APFS: UUID lookup unavailable uuid=%.36s window=%s\n", uuid,
          windowName);
    if (kind) native_diting_log_ufs_window_media(windowKey);
    return 0;
  }

  unsigned matches = 0;
  bool accepted = false;
  dev_t selected = NODEV;
  IOService *rootIdentity = nullptr;
  char selectedPath[64] = {};
  while (OSObject *object = iterator->getNextObject()) {
    IOService *media = OSDynamicCast(IOService, object);
    if (!media) continue;
    ++matches;
    if (matches != 1) { accepted = false; break; }
    OSString *identity = OSDynamicCast(OSString, media->getProperty("UUID"));
    OSString *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));
    OSNumber *major = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMajorKey));
    OSNumber *minor = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMinorKey));
    if (!identity || strcmp(identity->getCStringNoCopy(), uuid) || !name || !major || !minor ||
        !name->getLength() || name->getLength() >= sizeof(selectedPath) - 6 ||
        name->getLength() >= pathSize - 6 || major->unsigned64BitValue() > 255 ||
        minor->unsigned64BitValue() > 0xffffff) {
      IOLog("DITING APFS: UUID candidate malformed uuid=%.36s identity=%d bsd=%d major=%d minor=%d\n",
            uuid, identity != nullptr, name != nullptr, major != nullptr, minor != nullptr);
      continue;
    }

    bool validWindow = false;
    bool foundUfsWindow = false;
    unsigned depth = 0;
    for (IOService *provider = media; provider && depth < 64;
         provider = provider->getProvider(), ++depth) {
      DitingUfsBlock *block = OSDynamicCast(DitingUfsBlock, provider);
      if (!block) continue;
      foundUfsWindow = true;
      validWindow = block->getProperty(windowKey) == kOSBooleanTrue &&
          block->getProperty("DitingUfsWindow") == kOSBooleanTrue;
      if(kind==2) {
        validWindow=validWindow && block->getProperty("DitingWritable")==kOSBooleanTrue &&
            media->getProperty(kIOMediaWritableKey)==kOSBooleanTrue;
      }
      break;
    }
    if (!validWindow) {
      IOLog("DITING APFS: UUID candidate rejected uuid=%.36s bsd=%s ufs-window=%d depth=%u window=%s\n",
            uuid, name->getCStringNoCopy(), foundUfsWindow, depth,
            windowName);
      continue;
    }

    selected = static_cast<dev_t>(makedev(major->unsigned32BitValue(), minor->unsigned32BitValue()));
    snprintf(selectedPath, sizeof(selectedPath), "/dev/%s", name->getCStringNoCopy());
    accepted = true;
    if (!kind) {media->retain();rootIdentity=media;}
  }
  iterator->release();
  if (!accepted || matches != 1) {
    IOLog("DITING APFS: UUID lookup miss wanted=%.36s matches=%u accepted=%d window=%s\n",
          uuid, matches, accepted, windowName);
    if (kind) native_diting_log_ufs_window_media(windowKey);
    OSSafeReleaseNULL(rootIdentity);
    return 0;
  }
  if (rootIdentity) {
    // A partition client needs the actual root IOMedia, not a placeholder
    // platform service. UUID, BSD identity, unique match and UFS OS ancestry
    // have all been checked before publishing the standard root marker.
    rootIdentity->setProperty("EmbeddedDeviceTypeRoot", true);
    IOLog("DITING APFS: root media identity published on %s\n", selectedPath);
    rootIdentity->release();
    publishWholeStorageSize();
  }
  *device = selected;
  strlcpy(path, selectedPath, pathSize);
  IOLog("DITING APFS: UUID %.36s bound to %s UFS window %s\n", uuid,
        windowName, selectedPath);
  return 1;
}

extern "C" int native_diting_ufs_data_volume_device(const char *uuid,dev_t *device,
    char *path,size_t pathSize,uint64_t *bytes) {
  if(!bytes)return 0;
  *bytes=0;
  if(!native_diting_ufs_volume_device(uuid,2,device,path,pathSize))return 0;
  for(unsigned i=0;i<gRootWindowCount;++i)if(!strcmp(gRootWindows[i].name,"Data")) {
    *bytes=gRootWindows[i].size;return 1;
  }
  return 0;
}

bool DitingUfsBlock::init(OSDictionary *properties, const RootDiskWindow &selected) {
  if (!selected.name || !selected.product || !selected.signature || !selected.size ||
      (selected.baseByte & 4095) || (selected.size & 511) ||
      !IOBlockStorageDevice::init(properties)) return false;
  window = selected;
  return true;
}
bool DitingUfsBlock::start(IOService *provider) {
  bounce = static_cast<uint8_t *>(IOMalloc(4096));
  if (!bounce || !gHost.ready || !window.size || !IOBlockStorageDevice::start(provider)) return false;
  gRootDiagnostic.stage = "first root read";
  if (hostRead4k(0, window.baseByte / 4096, 1, bounce) != kIOReturnSuccess)
    return transportFailure("first root read");
  const bool expected = !memcmp(bounce + window.signatureOffset, window.signature, strlen(window.signature));
  // New restores publish a raw APFS OS container, while older OS inputs use
  // a GPT disk. Both are actual media formats handled by IOStorage/APFS.
  const bool rawApfsRoot = !strcmp(window.name, "OS") && !memcmp(bounce + 32, "NXSB", 4) &&
    OSReadLittleInt32(bounce, 36) == 4096;
  if (!expected && !rawApfsRoot) {
    // Invalid filesystem contents belong to this window, not to the shared
    // UFS controller. Do not invalidate already published OS/SystemOS disks.
    IOLog("DITING_UFS: %s window has no supported filesystem header base=%llx bytes=%llx; media not published\n",
          window.name, window.baseByte, window.size);
    char detail[96];
    snprintf(detail, sizeof(detail), "%s filesystem header invalid", window.name);
    DitingProbeRecord(4, "ufs-transport", DitingProbeFail, detail, window.baseByte);
    return false;
  }
  gRootDiagnostic.windowBytes = window.size;
  const bool writableWindow = windowWritable();
  IOLog("DITING_UFS: SHNGROOT %s first read complete signature=1 base=%llx bytes=%llx; publish 512-byte %s disk\n",
        window.name, window.baseByte, window.size, writableWindow ? "read-write" : "read-only");
  setProperty("DitingReadOnly", !writableWindow);
  setProperty("DitingWritable", writableWindow);
  setProperty("DitingUfsWindow", true);
  setProperty("DitingRootWindow", !strcmp(window.name, "OS"));
  setProperty("DitingSystemOSWindow", !strcmp(window.name, "SystemOS"));
  setProperty("DitingDataWindow", !strcmp(window.name, "Data"));
  setProperty("Physical Interconnect", "UFS");
  online = true; registerService();
  char detail[96];
  snprintf(detail, sizeof(detail), "SHNGROOT %s disk published", window.name);
  DitingProbeRecord(4, "ufs-transport", DitingProbePass, detail, window.size);
  return true;
}
void DitingUfsBlock::free() {
  if (bounce) IOFree(bounce, 4096);
  IOBlockStorageDevice::free();
}
IOReturn DitingUfsBlock::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,
                                      IOStorageAttributes *attributes, IOStorageCompletion *completion) {
  const uint64_t rootBlocks = window.size / kRootLogicalBlock;
  const bool write = buffer && buffer->getDirection() == kIODirectionOut;
  if (!buffer || !completion || !completion->action || !count || block >= rootBlocks ||
      count > rootBlocks - block || count > UINT64_MAX / kRootLogicalBlock ||
      buffer->getLength() < count * kRootLogicalBlock ||
      (buffer->getDirection() != kIODirectionIn && !write))
    return kIOReturnBadArgument;
  if (write && !windowWritable())
    return kIOReturnNotWritable;
  if (!online || !gHost.ready) return kIOReturnNotReady;
  uint64_t done = 0, bytes = count * kRootLogicalBlock;
  if (gQueue.on && !((block | count) & 7))
    return queueReadWrite(window, buffer, block * kRootLogicalBlock, bytes, write,
        !gQueue.cached || (attributes && (attributes->options & kIOStorageOptionForceUnitAccess)), *completion);
  IOReturn result = kIOReturnSuccess;
  while (done < bytes) {
    uint64_t run = 0;
    const uint64_t absolute = window.locate(block * kRootLogicalBlock + done, &run);
    if (!run) { result = kIOReturnBadArgument; break; }
    const uint32_t inside = static_cast<uint32_t>(absolute & 4095);
    uint64_t wanted = bytes - done;
    if (wanted > run) wanted = run;
    if (wanted > kDataMax - inside) wanted = kDataMax - inside;
    uint32_t physicalBlocks = static_cast<uint32_t>((inside + wanted + 4095) / 4096);
    uint64_t available = uint64_t(physicalBlocks) * 4096 - inside;
    uint64_t take = wanted < available ? wanted : available;
    if (write) {
      uint64_t writeStart = absolute & ~UINT64_C(4095);
      uint64_t writeEnd = writeStart + uint64_t(physicalBlocks) * 4096;
      // Pieces and writable windows are whole 4 KiB blocks, so the piece's end also bounds the block rounded up.
      if ((!window.mapped && writeStart < window.baseByte) || writeEnd < writeStart || writeEnd > absolute + run) {
        result = kIOReturnNotWritable;
        break;
      }
    }
    hostLock();
    if (!gHost.ready || gHost.poisoned) {
      result = kIOReturnNotReady;
    } else {
      // Prepared storage descriptors can copy directly to/from the shared
      // payload. Keep ownership until the copy and any RMW write complete.
      // Full physical-block writes need no read of the old contents.
      if (!write || inside || take != uint64_t(physicalBlocks) * 4096)
        result = hostRead4kLocked(0, absolute / 4096, physicalBlocks);
      if (result == kIOReturnSuccess && write && !hostIdle()) result = kIOReturnNotReady;
      if (result == kIOReturnSuccess) {
        uint8_t *data = gHost.virt + kDataOffset + inside;
        uint64_t copied = write ? buffer->readBytes(done, data, take) : buffer->writeBytes(done, data, take);
        if (copied != take) result = kIOReturnUnderrun;
        else if (write) result = hostWrite4kLocked(0, absolute / 4096, physicalBlocks);
      }
    }
    hostUnlock();
    if (result != kIOReturnSuccess) break;
    done += take;
  }
  if (result == kIOReturnNotReady && gHost.ready)
    result = kIOReturnIOError;   // refused five times by the device: this request failed, the disk did not
  else if (result != kIOReturnSuccess && result != kIOReturnNotWritable)
    transportFailure(write ? "block write failed" : "block read failed");
  completion->action(completion->target, completion->parameter, result, done);
  return kIOReturnSuccess;
}
extern "C" bool diting_ufs_transport_start(IOService *provider) {
  if (gTransportAttempted) {
    IOLog("DITING_UFS: transport attempt already completed; skip duplicate match\n");
    return false;
  }
  gTransportAttempted = true;
  // A built-in transport has no separate kext dependency record. Explicitly
  // start the genuine family and its personalities before using its classes.
  OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOStorageFamily");
  if (loaded != kOSReturnSuccess) {
    gRootDiagnostic.result = static_cast<uint32_t>(loaded);
    return transportFailure("IOStorageFamily load/start failed");
  }
  loaded = OSKextLoadKextWithIdentifier("com.apple.filesystems.apfs");
  if (loaded != kOSReturnSuccess) {
    gRootDiagnostic.result = static_cast<uint32_t>(loaded);
    return transportFailure("APFS load/start failed");
  }
  // Original prelinked storage metadata must be initialized before allocation.
  OSSharedPtr<const OSSymbol> name(OSSymbol::withCStringNoCopy("IOBlockStorageDevice"), OSNoRetain);
  const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name.get()) : nullptr;
  if (!meta || (meta != &IOBlockStorageDevice::gMetaClass &&
                IOBlockStorageDevice::gMetaClass.getSuperClass() != meta))
    return transportFailure("original storage metaclass not registered");
  if (meta->getClassSize() != sizeof(IOBlockStorageDevice) || meta->getSuperClass() != &IOService::gMetaClass)
    return transportFailure("original storage class/parent ABI mismatch");
  IOService *device = provider ? provider->getProvider() : nullptr;
  OSObject *firstProperty = device ? device->getProperty("unixnu,userdata-first-lba") : nullptr;
  OSObject *lastProperty = device ? device->getProperty("unixnu,userdata-last-lba") : nullptr;
  OSData *firstData = OSDynamicCast(OSData, firstProperty);
  OSData *lastData = OSDynamicCast(OSData, lastProperty);
  if ((firstProperty && (!firstData || firstData->getLength() != sizeof(uint64_t))) ||
      (lastProperty && (!lastData || lastData->getLength() != sizeof(uint64_t))) ||
      (!!firstProperty != !!lastProperty))
    return transportFailure("invalid userdata geometry properties");
  uint64_t expectedFirst, expectedLast;
  OSObject *mapProperty = device ? device->getProperty("pong,storage-map") : nullptr;
  OSData *mapData = OSDynamicCast(OSData, mapProperty);
  if (mapProperty && (!mapData || !pongParseMap(static_cast<const uint8_t *>(mapData->getBytesNoCopy()), mapData->getLength(), &gPongMap))) {
    gPongMap.count = 0;
    return transportFailure("invalid pong storage map");
  }
  if (!ufsExpectedUserdataGeometry(firstData ? firstData->getBytesNoCopy() : nullptr,
                                   firstData ? firstData->getLength() : 0,
                                   lastData ? lastData->getBytesNoCopy() : nullptr,
                                   lastData ? lastData->getLength() : 0,
                                   &expectedFirst, &expectedLast))
    return transportFailure("invalid userdata geometry properties");
  if (!hostBringUp()) return false;
  RootLayout layout;
  const char *why = nullptr;
  if (!findRootLayout(&layout, &why)) return transportFailure(why);
  if (layout.userdataFirst != expectedFirst || layout.userdataLast != expectedLast ||
      layout.userdataLast >= gHost.blocks)
    return transportFailure("userdata geometry changed");
  if (gPongMap.count) {
    if (gPongMap.first != layout.userdataFirst || gPongMap.last != layout.userdataLast)
      return transportFailure("storage map is for another userdata");
    if (hostRead4k(0, gPongMap.stamp, 1, gScratch) != kIOReturnSuccess || !pongStampMatches(&gPongMap, gScratch))
      return transportFailure("iOS files are gone from Android's storage");
    // gLogUserdataFirst stays 0: the log ring (56 GiB) and firmware package (64 GiB) offsets are Android's data here.
    hostTune();
    if (!gHost.ready) return transportFailure("storage tuning");
  } else {
    if (layout.manifestStatus) return transportFailure("invalid SHNGROOT manifest/hash/bounds");
    gLogUserdataFirst = layout.userdataFirst;
    gLogUserdataLast = layout.userdataLast;
  }
  static const struct { const char *name, *product, *signature; unsigned offset; } wanted[] = {
    {"OS", "Diting OS root", "EFI PART", 512},
    {"SystemOS", "Diting SystemOS", "NXSB", 32},
#if XNU_DITING_UFS_DATA
    {"Data", "Diting persistent Data", "EFI PART", 512},
#endif
  };
  gRootWindowCount = 0;
  for (const auto &item : wanted) {
    bool found = false;
    if (gPongMap.count) {
      const uint32_t number = gRootWindowCount;   // wanted[] and the map share the order OS, SystemOS, Data
      uint64_t run = 0;
      gRootWindows[gRootWindowCount++] = {item.name, item.product, item.signature, item.offset,
        pongLocate(&gPongMap, number, 0, &run) * 4096ULL, gPongMap.blocks[number] * 4096ULL, number + 1};
      continue;
    }
    for (uint32_t index = 0; index < layout.windows; ++index) {
      if (strcmp(layout.window[index].name, item.name)) continue;
      if (gRootWindowCount >= 3) return transportFailure("too many SHNGROOT disks");
      gRootWindows[gRootWindowCount++] = {item.name, item.product, item.signature, item.offset,
        layout.userdataFirst * 4096ULL + layout.window[index].offset, layout.window[index].size, 0};
      found = true;
      break;
    }
    if (!found) return transportFailure("required SHNGROOT window missing");
  }
  bool rootPublished = false;
  for (unsigned index = 0; index < gRootWindowCount; ++index) {
    OSSharedPtr<DitingUfsBlock> block(new DitingUfsBlock, OSNoRetain);
    if (!block || !block->init(nullptr, gRootWindows[index]) || !block->attach(provider))
      return transportFailure("block allocation/attachment");
    if (!block->start(provider)) {
      block->detach(provider);
      // Actual I/O/controller failures still stop further DMA. A rejected
      // filesystem header leaves the transport usable for the other windows.
      if (!gHost.ready) return false;
      continue;
    }
    if (!strcmp(gRootWindows[index].name, "OS")) rootPublished = true;
  }
  return rootPublished;
}

extern "C" bool diting_ufs_ready(void) {
  if (__atomic_load_n(&gWifiUfsReady,__ATOMIC_ACQUIRE)) return true;
  // pong RAM-only: with no ufshc node UFS never takes its SMMU stream, so Wi-Fi and USB have nothing to wait for.
  IORegistryEntry *ufs = IORegistryEntry::fromPath("/arm-io/ufshc", gIODTPlane);
  if (ufs) { ufs->release(); return false; }
  __atomic_store_n(&gWifiUfsReady,1,__ATOMIC_RELEASE);
  return true;
}

extern "C" int diting_ufs_write_log_blocks(const void *buf, uint32_t bytes) {
  static constexpr uint64_t kLogOffsetBlocks = 14680064ULL; // 56 GiB into sda37 (outside OS/SystemOS/AppOS/Data[0..43.2 GiB] and below PWF2[64 GiB])
  if (!buf || !bytes || (bytes & 4095) || !gHost.lock || !gHost.writable || !gLogUserdataFirst) return -1;
  uint32_t totalBlocks = bytes / 4096;
  uint64_t lba = gLogUserdataFirst + kLogOffsetBlocks;
  if (lba + totalBlocks > gLogUserdataLast) return -2;
  hostLock();
  IOReturn rc = kIOReturnNotReady;
  if (gHost.ready && !gHost.poisoned && hostIdle()) {
    rc = kIOReturnSuccess;
    uint32_t done = 0;
    const uint8_t *src = static_cast<const uint8_t *>(buf);
    while (done < totalBlocks && rc == kIOReturnSuccess) {
      uint32_t chunk = totalBlocks - done;
      if (chunk > (kDataMax / 4096)) chunk = (kDataMax / 4096);
      memcpy(gHost.virt + kDataOffset, src + uint64_t(done) * 4096, uint64_t(chunk) * 4096);
      rc = hostWrite4kLocked(0, lba + done, chunk);
      done += chunk;
    }
  }
  hostUnlock();
  return rc == kIOReturnSuccess ? 0 : -3;
}

extern "C" int diting_ufs_write_log_blocks_panic(const void *buf, uint32_t bytes) {
  static constexpr uint64_t kLogOffsetBlocks = 14680064ULL; // 56 GiB into sda37 (outside Data and below PWF2)
  if (!buf || !bytes || (bytes & 4095) || !gHost.writable || !gLogUserdataFirst || !gHost.ready || gHost.poisoned) return -1;
  uint32_t totalBlocks = bytes / 4096;
  uint64_t lba = gLogUserdataFirst + kLogOffsetBlocks;
  if (lba + totalBlocks > gLogUserdataLast) return -2;
  for (uint32_t w = 0; w < 50000 && !hostIdle(); ++w) IODelay(1);
  if (!hostIdle()) return -4;
  IOReturn rc = kIOReturnSuccess;
  uint32_t done = 0;
  const uint8_t *src = static_cast<const uint8_t *>(buf);
  while (done < totalBlocks && rc == kIOReturnSuccess) {
    uint32_t chunk = totalBlocks - done;
    if (chunk > (kDataMax / 4096)) chunk = (kDataMax / 4096);
    memcpy(gHost.virt + kDataOffset, src + uint64_t(done) * 4096, uint64_t(chunk) * 4096);
    rc = hostWrite4kLocked(0, lba + done, chunk);
    done += chunk;
  }
  return rc == kIOReturnSuccess ? 0 : -3;
}

extern "C" int diting_ufs_read_fw_blocks(uint32_t blockOffset, void *buf, uint32_t bytes) {
  static constexpr uint64_t kFwOffsetBlocks = 16777216ULL; // 64 GiB into sda37 (outside OS/SystemOS/AppOS/Data/Log)
  static constexpr uint64_t kFwMaxBlocks = 16384ULL;       // 64 MiB firmware pack window
  if (!buf || !bytes || (bytes & 4095) || !gHost.lock || !gLogUserdataFirst) return -1;
  uint32_t totalBlocks = bytes / 4096;
  if (uint64_t(blockOffset) + totalBlocks > kFwMaxBlocks) return -2;
  uint64_t lba = gLogUserdataFirst + kFwOffsetBlocks + blockOffset;
  if (lba + totalBlocks > gLogUserdataLast) return -2;
  hostLock();
  IOReturn rc = kIOReturnNotReady;
  if (gHost.ready && !gHost.poisoned && hostIdle()) {
    rc = kIOReturnSuccess;
    uint32_t done = 0;
    uint8_t *dst = static_cast<uint8_t *>(buf);
    while (done < totalBlocks && rc == kIOReturnSuccess) {
      uint32_t chunk = totalBlocks - done;
      if (chunk > (kDataMax / 4096)) chunk = (kDataMax / 4096);
      rc = hostRead4kLocked(0, lba + done, chunk);
      if (rc == kIOReturnSuccess) {
        memcpy(dst + uint64_t(done) * 4096, gHost.virt + kDataOffset, uint64_t(chunk) * 4096);
      }
      done += chunk;
    }
  }
  hostUnlock();
  return rc == kIOReturnSuccess ? 0 : -3;
}

// modemst1, modemst2, fsg and fsc, in RAM, for PongModem27.cpp: its caller owns the copies. nullptr, or why not.
extern "C" const char *pong_efs_read(uint8_t *copy[4], uint32_t bytes[4]) {
  unsigned stage = 0;
  if (!PE_parse_boot_argn("pong_modem", &stage, sizeof stage) || stage < 5) return "not asked for";
  if (!gHost.lock || !gHost.ready || gHost.poisoned) return "storage is not up";
  return efsCopy(kEfsParts, copy, bytes);
}
