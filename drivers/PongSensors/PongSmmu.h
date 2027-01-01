// SPDX-License-Identifier: BSD-2-Clause-Patent
// A device's own translation context in the Apps SMMU, over the given ranges alone, and memory for it: the Wi-Fi driver's sequence.
#ifndef PONG_SMMU_H
#define PONG_SMMU_H
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMapper.h>
#include "../DitingAdreno/ArmSmmu4K/ArmSmmu4KProgram.h"
#include "../DitingPower/DitingPlatformResources.h"
#include "../NativeUfs/SmmuTakeover.h"

struct PongSmmu {
    volatile uint8_t *va;
    static volatile uint32_t *at(void *c, size_t o) {return reinterpret_cast<volatile uint32_t *>(static_cast<PongSmmu *>(c)->va + o);}
    uint32_t r(size_t o) {return *at(this, o);}
    void w(size_t o, uint32_t v) {*at(this, o) = v; __asm__ volatile("dsb sy" ::: "memory");}
    static bool bad(size_t o, size_t n) {return (o & (n - 1)) || o > 0x100000 - n;}
    static int read32(void *c, size_t o, uint32_t *v) {if (bad(o, 4)) return -1; *v = *at(c, o); return 0;}
    static int read64(void *c, size_t o, uint64_t *v) {if (bad(o, 8)) return -1; *v = *reinterpret_cast<volatile uint64_t *>(at(c, o)); return 0;}
    static int write32(void *c, size_t o, uint32_t v) {if (bad(o, 4)) return -1; static_cast<PongSmmu *>(c)->w(o, v); return 0;}
    static int write64(void *c, size_t o, uint64_t v) {
        if (bad(o, 8)) return -1;
        *reinterpret_cast<volatile uint64_t *>(at(c, o)) = v; __asm__ volatile("dsb sy" ::: "memory"); return 0;
    }
    static int barrier(void *) {__asm__ volatile("dsb sy" ::: "memory"); return 0;}
};
// Physically contiguous and write-combined: the CPU's view stays coherent with the DSP's without cache maintenance.
static inline void *pongContiguous(size_t bytes, uint64_t *physical) {
    IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut) |
        IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMapWriteCombineCache), bytes, 4096);
    IOByteCount span = 0;
    *physical = d ? d->getPhysicalSegment(0, &span, kIOMemoryMapperNone) : 0;
    if (!*physical || (*physical & 4095) || span < bytes || *physical + bytes > (1ull << 36)) {OSSafeReleaseNULL(d); return nullptr;}
    bzero(d->getBytesNoCopy(), bytes);
    return d->getBytesNoCopy();  // owned until reset: the DSP may hold it as long as it runs
}
// Ranges sorted by address; end is past the last one. nullptr, or why not. *bank: the context's registers, for reading faults.
static inline const char *pongSmmuMap(uint16_t stream, const ArmSmmu4KRange *ranges, unsigned count, uint64_t end, volatile uint8_t **bank = nullptr) {
    constexpr uint32_t kTableBytes = 64 << 10;
    uint64_t tablePhysical = 0, bytes = 0;
    for (unsigned i = 0; i < count; ++i) bytes += ranges[i].bytes;
    auto *tables = static_cast<uint64_t *>(pongContiguous(kTableBytes, &tablePhysical));
    IODeviceMemory *memory = IODeviceMemory::withRange(0x15000000, 0x100000);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    if (!tables || !map) return "no memory for the SMMU tables";
    PongSmmu smmu = {reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress())};
    if (IOMapper::gSystem) return "unexpected system IOMapper";
    ArmSmmu4KConfig config = {32, 36, tablePhysical, size_t(bytes / 4096)};
    ArmSmmu4KResult built = {};
    if (ArmSmmu4KBuild(&config, ranges, count, tables, kTableBytes / 4096, &built) != ArmSmmu4KSuccess) return "SMMU page tables";
    __asm__ volatile("dsb sy" ::: "memory");
    if (!diting_smmu_lease_lock()) return "SMMU lease";
    const char *error = nullptr;
    const auto plan = planUfsSmmu(stream, ranges[0].iova, end - ranges[0].iova, [&](unsigned o) {return smmu.r(o);}, 78, 120);
    if (plan.error) error = plan.error;
    else {
        ArmSmmu4KContextConfig context = {};
        context.lower = &config; context.lower_tables = &built; context.id0 = smmu.r(0x20); context.id2 = smmu.r(0x28);
        context.asid = stream; context.coherent_walk = 1; context.polled_faults = 1; context.ignore_top_byte = 1; context.shared_asid = 1;
        const ArmSmmu4KIo io = {&smmu, 0x100000, PongSmmu::read32, PongSmmu::read64, PongSmmu::write32, PongSmmu::write64, PongSmmu::barrier, 1};
        ArmSmmu4KProgramResult programmed = {};
        if (ArmSmmu4KProgramDisabledContext(&io, plan.bank, &context, 20000, &programmed) != ArmSmmu4KSuccess) error = "SMMU context";
        else {
            smmu.w(0xc00 + 4 * plan.slot, plan.bank);
            if (!plan.migrate && !plan.reuse) smmu.w(0x800 + 4 * plan.slot, 0x80000000u | stream);
            if (smmu.r(0xc00 + 4 * plan.slot) != plan.bank || smmu.r(0x800 + 4 * plan.slot) != (0x80000000u | stream)) error = "SMMU stream routing";
        }
    }
    diting_smmu_lease_unlock();
    if (bank && !error) *bank = smmu.va + (plan.pages + plan.bank) * 4096;
    return error;
}
#endif
