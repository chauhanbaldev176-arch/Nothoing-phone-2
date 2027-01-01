// SPDX-License-Identifier: BSD-2-Clause-Patent
// Nothing Phone (2) vibration motor (Awinic AW8692x) for iOS 27 arm64e. On unless pong_haptic says otherwise:
//   pong_haptic=0  off
//   pong_haptic=1  release reset, read the chip ID and report it, reset again; nothing is written to the chip
//   pong_haptic=2  configure the chip and serve pong_haptic_play()
//   pong_haptic_f0=N  this unit's resonance in 0.1 Hz (Android: persist haptics/f0); default 1700 from the FDT
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "PongI2cGpio.h"
#include "PongAw8692x.h"
#include "PongHaptic.h"

namespace {
// Live FDT: i2c@88c000 (QUP2 SE18) gpio68 SDA / gpio69 SCL, haptic@5a reset gpio99 (active low), irq gpio51 (unused).
// The serial engine is not used: the pins are borrowed per transaction and given back as found.
constexpr uint64_t kPinsPhys = 0x0f100000ULL, kPinsSize = 0x64000ULL;
constexpr unsigned kSda = 68, kScl = 69, kReset = 99;
constexpr uint8_t kAddress = 0x5a;

IOMemoryMap *gMap;
uintptr_t gPins;
IOLock *gLock;
PongI2c gBus;
PongAw gChip;
unsigned gMode, gPlayed;
volatile uint32_t gCancel;
struct { bool pending; unsigned ms, strength; } gRequest;

uint32_t rd(uintptr_t a) { uint32_t v = *reinterpret_cast<volatile uint32_t *>(a); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
void wr(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(a) = v; __asm__ volatile("dsb oshst" ::: "memory"); }
uintptr_t cfg(unsigned pin) { return gPins + 0x1000UL * pin; }
uintptr_t io(unsigned pin) { return cfg(pin) + 4; }
void setPin(unsigned pin, bool output, unsigned pull) { // plain GPIO, 2 mA; keeps the pad's ownership bits
    const uint32_t old = rd(cfg(pin));
    wr(cfg(pin), (old & ~0x3ffu) | ((old & (1u << 11)) ? 1u << 12 : 0) | pull | (output ? 1u << 9 : 0));
}
void holdReset(bool held) { wr(io(kReset), held ? 0 : 2); setPin(kReset, true, 0); }

void lineRelease(void *, bool scl, bool high) { setPin(scl ? kScl : kSda, !high, 3); }
bool lineLevel(void *, bool scl) { return rd(io(scl ? kScl : kSda)) & 1; }
void halfBit(void *) { IODelay(4); }

bool transfer(const uint8_t *tx, unsigned tn, uint8_t *rx, unsigned rn) {
    const unsigned pins[2] = {kSda, kScl};
    uint32_t foundCfg[2], foundIo[2];
    for (unsigned i = 0; i < 2; ++i) { foundCfg[i] = rd(cfg(pins[i])); foundIo[i] = rd(io(pins[i])); }
    for (unsigned pin : pins) { setPin(pin, false, 3); wr(io(pin), 0); } // let go first, then a zero to drive
    const bool ok = pong_i2c_transfer(&gBus, kAddress, tx, tn, rx, rn);
    for (unsigned i = 0; i < 2; ++i) { wr(cfg(pins[i]), foundCfg[i]); wr(io(pins[i]), foundIo[i] & 2); }
    return ok;
}
bool chipRead(void *, uint8_t reg, uint8_t *v, unsigned n) { return transfer(&reg, 1, v, n); }
bool chipWrite(void *, uint8_t reg, const uint8_t *v, unsigned n) {
    uint8_t b[33];
    if (n >= sizeof b) return false;
    b[0] = reg;
    memcpy(b + 1, v, n);
    return transfer(b, n + 1, nullptr, 0);
}
void sleepMs(void *, unsigned ms) { IOSleep(ms); }
uint64_t nowMs(void *) { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }

void giveUp(const char *what) {
    holdReset(true);
    IOLog("PONG_HAPTIC: %s chip=%04x reg=%02x faults=%02x; chip held in reset\n", what, gChip.chipId, gChip.failedReg, gChip.faults);
}

void worker(void *, wait_result_t) {
    IODeviceMemory *memory = IODeviceMemory::withRange(kPinsPhys, kPinsSize);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!gMap) { IOLog("PONG_HAPTIC: cannot map TLMM\n"); return; }
    gPins = gMap->getVirtualAddress();
    holdReset(true);
    IOSleep(5);
    holdReset(false);
    IOSleep(10);
    if (gMode == 1) {
        const bool known = pong_aw_identify(&gChip);
        giveUp(known ? "probe found the chip:" : "probe failed:");
        gMode = 0; gLock = nullptr;   // the console may start it for real afterwards
        return;
    }
    if (!pong_aw_configure(&gChip)) return giveUp("setup failed:");
    IOLog("PONG_HAPTIC: ready chip=%04x period=%u continuous_gain=%u\n", gChip.chipId, gChip.period, pong_aw_continuous_gain());
    for (uint64_t restUntil = 0;;) {
        IOLockLock(gLock);
        while (!gRequest.pending) IOLockSleep(gLock, &gRequest, THREAD_UNINT);
        const unsigned ms = gRequest.ms, strength = gRequest.strength;
        gRequest.pending = false;
        __atomic_store_n(&gCancel, 0u, __ATOMIC_RELEASE);
        IOLockUnlock(gLock);
        // A buzz waits as long as the last one lasted, so back-to-back requests cannot heat the motor beyond half duty.
        while (ms && nowMs(nullptr) < restUntil && !__atomic_load_n(&gCancel, __ATOMIC_ACQUIRE)) IOSleep(10);
        if (__atomic_load_n(&gCancel, __ATOMIC_ACQUIRE)) continue;
        const uint64_t began = nowMs(nullptr);
        if (pong_aw_play(&gChip, ms, strength, &gCancel)) ++gPlayed;
        if (gChip.dead) return giveUp("stopped:");
        if (ms) restUntil = 2 * nowMs(nullptr) - began;
    }
}
} // namespace

extern "C" {
// Callable from any thread that may take a lock. The latest request wins and cuts the one playing.
bool pong_haptic_play(unsigned ms, unsigned strength) {
    if (gMode != 2 || !gLock || !gChip.ready || gChip.dead) return false;
    IOLockLock(gLock);
    gRequest.pending = strength != 0;
    gRequest.ms = ms;
    gRequest.strength = strength;
    __atomic_store_n(&gCancel, 1u, __ATOMIC_RELEASE);
    IOLockWakeup(gLock, &gRequest, true);
    IOLockUnlock(gLock);
    return true;
}

unsigned pong_haptic_usb_command(const char *line, char *out, unsigned cap) {
    if (!out || cap < 64) return 0;
    const char *p = line ? line : "";
    if (!strncmp(p, "haptic", 6)) p += 6;
    while (*p == ' ') ++p;
    int n = 0;
    if (!gLock && (!strcmp(p, "start 1") || !strcmp(p, "start 2"))) {   // the boot-arg, given later
        gMode = unsigned(p[6] - '0');
        pong_haptic27_start();
        n = snprintf(out, cap, "HAPTIC start %u asked\n", gMode);
    } else if (!strcmp(p, "click")) n = snprintf(out, cap, "HAPTIC click accepted=%u\n", pong_haptic_play(0, 255));
    else if (!strcmp(p, "buzz")) n = snprintf(out, cap, "HAPTIC buzz accepted=%u\n", pong_haptic_play(200, 255));
    else if (!strcmp(p, "stop")) n = snprintf(out, cap, "HAPTIC stop accepted=%u\n", pong_haptic_play(0, 0));
    else n = snprintf(out, cap, "HAPTIC mode=%u ready=%u dead=%u chip=%04x f0=%u period=%u played=%u failed_reg=%02x faults=%02x usage=haptic click|buzz|stop\n",
                      gMode, gChip.ready, gChip.dead, gChip.chipId, gChip.f0, gChip.period, gPlayed, gChip.failedReg, gChip.faults);
    return n <= 0 ? 0 : unsigned(n) < cap ? unsigned(n) : cap - 1;
}

void pong_haptic27_start(void) {
    if (gLock) return;
    if (!gMode && !PE_parse_boot_argn("pong_haptic", &gMode, sizeof(gMode))) gMode = 2;
    if (gMode < 1 || gMode > 2) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    gBus.release = lineRelease; gBus.level = lineLevel; gBus.halfBit = halfBit;
    gChip.read = chipRead; gChip.write = chipWrite; gChip.sleepMs = sleepMs; gChip.nowMs = nowMs;
    gChip.f0 = PONG_AW_F0_DEFAULT;
    PE_parse_boot_argn("pong_haptic_f0", &gChip.f0, sizeof(gChip.f0));
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
}
