// SPDX-License-Identifier: BSD-2-Clause-Patent
// NVRAM bank in RAM. Without a controller IOPlatformExpert never publishes the "IONVRAM" resource that iOS waits for.
// Changes last until the next boot: pong is RAM-only and has no Apple NVRAM.
#include <IOKit/nvram/IONVRAMController.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>

class PongNvram : public IONVRAMController {
  OSDeclareDefaultStructors(PongNvram)
  static constexpr IOByteCount kBytes = 0x2000;   // nvram-bank-size in the device tree
  UInt8 bank[kBytes];
public:
  bool start(IOService *provider) override {   // begins as the image the kernel already booted with
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *image = chosen ? OSDynamicCast(OSData, chosen->getProperty("nvram-proxy-data")) : nullptr;
    const bool ok = image && image->getLength() == kBytes && IONVRAMController::start(provider);
    if (ok) { memcpy(bank, image->getBytesNoCopy(), kBytes); registerService(); }
    OSSafeReleaseNULL(chosen);
    return ok;
  }
  IOReturn select(uint32_t which) override { return which ? kIOReturnBadArgument : kIOReturnSuccess; }
  IOReturn eraseBank(void) override { memset(bank, 0xff, sizeof(bank)); return kIOReturnSuccess; }
  void sync(void) override {}
  IOReturn read(IOByteCount at, UInt8 *out, IOByteCount bytes) override {
    if (at > kBytes || bytes > kBytes - at) return kIOReturnBadArgument;
    memcpy(out, bank + at, bytes); return kIOReturnSuccess;
  }
  IOReturn write(IOByteCount at, UInt8 *in, IOByteCount bytes) override {
    if (at > kBytes || bytes > kBytes - at) return kIOReturnBadArgument;
    memcpy(bank + at, in, bytes); return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(PongNvram, IONVRAMController)

extern "C" void pong_nvram_start(void) {
  IOService *parent = IOService::getResourceService();
  PongNvram *nvram = new PongNvram;
  const bool ok = parent && nvram && nvram->init() && nvram->attach(parent) && nvram->start(parent);
  IOLog("PongNvram: RAM bank %s\n", ok ? "registered" : "not started");
  OSSafeReleaseNULL(nvram);
}
