// SPDX-License-Identifier: BSD-2-Clause-Patent
// Nothing Phone (2) (pong / SM8475) Goodix Berlin-D SPI touch driver for iOS 27 arm64e.
// Structure follows UniXNU DitingTouch27.cpp: it is the producer for the
// unchanged NativeHidInput27.cpp ABI (native_touch_* seqlock + sink), so it
// replaces DitingTouch27.cpp in the build (both define those symbols).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "DitingPlatformResources.h"
#include "DitingGccVotes.h"
#include "QcomRpmh.h"
#include "DitingGeniSpi.h"
#include "PongBrlProtocol.h"
#include "PongInject.h"

extern "C" {
volatile uint32_t native_touch_seq;
volatile uint32_t native_touch_count;
volatile uint32_t native_touch_hid_reports;
volatile int native_touch_xs[12];
volatile int native_touch_ys[12];
volatile int native_touch_ids[12];
processor_t cpu_to_processor(int cpu);
processor_t thread_bind(processor_t processor);
}

namespace {
static void (*gTouchSink)(void *);
static void *gTouchSinkCtx;
static IOLock *gSinkLock;

static IOMemoryMap *gTlmmMap, *gGccMap, *gSeMap, *gCmdDbMap;
static uintptr_t gTlmm, gGcc, gSe, gCmdDb;

// pong live FDT: spi@990000 (QUP0 SE4), TLMM 0xf000000, cmd-db 0x80860000.
static constexpr uint64_t kTlmmPhys = 0x0f000000ULL, kTlmmSize = 0x300000ULL;
static constexpr uint64_t kGccPhys = 0x00100000ULL, kGccSize = 0x1f4200ULL;
static constexpr uint64_t kSePhys = 0x00990000ULL, kSeSize = 0x4000ULL;
static constexpr uint64_t kCmdDbPhys = 0x80860000ULL, kCmdDbSize = 0x20000ULL;
static constexpr uint32_t kGpioOffset = 0x100000u;
static constexpr uint32_t kPanelX = 1080u, kPanelY = 2412u; // goodix,panel-max-x/y
static constexpr uint32_t kXoHz = 19200000u;

// goodix,reset-gpio = tlmm 20, goodix,irq-gpio = tlmm 21 (falling edge, active low).
static unsigned gPinMiso = 16, gPinMosi = 17;
static constexpr unsigned kPinClk = 18, kPinCs = 19, kPinReset = 20, kPinInt = 21;
static constexpr unsigned kPinFuncSpi = 1; // "qup4"
static constexpr unsigned kPullNone = 0, kPullUp = 3;

static inline uint32_t rd(uintptr_t addr) {
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(addr);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}
static inline void wr(uintptr_t addr, uint32_t val) {
    __asm__ volatile("dsb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(addr) = val;
    __asm__ volatile("dsb oshst" ::: "memory");
}
static inline uint64_t nowUs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
static inline void sleepUs(unsigned us) { IODelay(us); }
static inline void sleepMs(unsigned ms) { IOSleep(ms); }

static inline uintptr_t gpioCfg(unsigned pin) { return gTlmm + kGpioOffset + 0x1000UL * pin; }
static inline uintptr_t gpioIo(unsigned pin) { return gTlmm + kGpioOffset + 0x1000UL * pin + 4; }

static bool gpioConfigure(unsigned pin, unsigned func, unsigned pull, unsigned ma, bool output) {
    uint32_t value = pull | (func << 2) | ((ma / 2 - 1) << 6) | (output ? (1u << 9) : 0);
    const uint32_t old = rd(gpioCfg(pin));
    if (old & (1u << 11)) value |= 1u << 12;
    wr(gpioCfg(pin), (old & ~0x3ffu) | value);
    const uint32_t mask = 0x3ffu | ((old & (1u << 11)) ? (1u << 12) : 0);
    return (rd(gpioCfg(pin)) & mask) == (value & mask);
}
static void gpioSet(unsigned pin, bool high) { wr(gpioIo(pin), high ? 2u : 0u); }
static bool gpioGet(unsigned pin) { return (rd(gpioIo(pin)) & 1u) != 0; }
static bool gpioOutput(unsigned pin, bool high, unsigned pull, unsigned ma) {
    gpioSet(pin, high);
    return gpioConfigure(pin, 0, pull, ma, true) && (((rd(gpioIo(pin)) & 2u) != 0) == high);
}

static uint32_t rpmhAddress(const char *name) {
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(0x20000));
    if (!copy) return 0;
    for (unsigned off = 0; off < 0x20000; off += 4) {
        uint32_t w = rd(gCmdDb + off);
        memcpy(copy + off, &w, 4);
    }
    QcomRpmhResource res = {};
    const int rc = qcom_cmd_db_find(copy, 0x20000, name, &res);
    IOFreeData(copy, 0x20000);
    return rc == 0 ? res.address : 0;
}

// pmic5 LDO in HPM (hardware mode 7), voltage in mV, enabled.
static bool ldoOn(const char *name, uint32_t mv) {
    const uint32_t base = rpmhAddress(name);
    if (!base || ((base >> 16) & 15) != 4) { // cmd-db slave 4 = VRM
        IOLog("PONG_TOUCH: cmd-db %s missing or not VRM (0x%x)\n", name, base);
        return false;
    }
    const uint32_t address[3] = {base + 8, base, base + 4};
    const uint32_t data[3] = {7u, mv, 1u};
    if (!diting_rpmh_vote_many(address, data, 3)) {
        IOLog("PONG_TOUCH: %s RPMh vote failed addr=0x%x\n", name, base);
        return false;
    }
    return true;
}

// FDT: iovdd-supply = pm8350c_l12 (ldoc12, 1.8 V), avdd-supply = pm8350c_l3
// (ldoc3, init 2.7 V; the vendor driver never sets a voltage). Order and settle
// times from brl_power_on(): IOVDD, 3 ms, AVDD, 15 ms. Reset is held low meanwhile.
static bool suppliesOn() {
    diting_rpmh_init();
    if (!ldoOn("ldoc12", 1800)) return false;
    sleepMs(3);
    if (!ldoOn("ldoc3", 2700)) return false;
    sleepMs(15);
    return true;
}

static uint32_t gSeSourceHz, gSeClockSel;
static uint32_t rcgRate(uint32_t cfg, uint32_t m, uint32_t notNMinusM) {
    static const uint32_t parent[8] = {kXoHz, 600000000u, 0, 0, 0, 0, 300000000u, 0};
    uint64_t hz = parent[(cfg >> 8) & 7];
    uint32_t div = cfg & 0x1fu, mode = (cfg >> 12) & 3u;
    if (div) hz = hz * 2 / (div + 1);
    if (mode) {
        uint32_t n = (~notNMinusM & 0xffffu) + (m & 0xffffu);
        if (n) hz = hz * (m & 0xffffu) / n;
    }
    return uint32_t(hz);
}

// Same SoC and SE as diting: QUP0 wrapper + SE4 votes and branch checks.
static bool clocksOn() {
    constexpr uint32_t kVoteQup0 = (1u << 9) | (1u << 8) | (1u << 6) | (1u << 7);
    constexpr uint32_t kVoteSe4 = (1u << 14);
    if (!diting_gcc_vote_update(kVoteQup0, 0)) return false;
    if (rd(gGcc + 0x274f8) & 1u) {
        for (uint32_t level = 0; level < 8; ++level) {
            uint32_t hz = rcgRate(rd(gGcc + 0x27500 + 4 * level),
                                  rd(gGcc + 0x27540 + 4 * level),
                                  rd(gGcc + 0x27580 + 4 * level));
            if (hz >= 4000000u && (gSeSourceHz == 0 || hz < gSeSourceHz)) {
                gSeSourceHz = hz;
                gSeClockSel = level;
            }
        }
        if (!gSeSourceHz) return false;
    } else {
        wr(gGcc + 0x274e8, (rd(gGcc + 0x274e8) & ~0x371fu) | 1u);
        wr(gGcc + 0x274e4, rd(gGcc + 0x274e4) | 1u);
        for (int i = 0; i < 500 && (rd(gGcc + 0x274e4) & 1u); ++i) sleepUs(10);
        if (rd(gGcc + 0x274e4) & 1u) return false;
        gSeSourceHz = kXoHz;
        gSeClockSel = 0;
    }
    if (!diting_gcc_vote_update(kVoteSe4, 0)) return false;
    for (int i = 0; i < 1000; ++i) {
        if (diting_gcc_branch_ready(rd(gGcc + 0x27004), true) &&
            diting_gcc_branch_ready(rd(gGcc + 0x27008), true) &&
            diting_gcc_branch_ready(rd(gGcc + 0x33000), false) &&
            diting_gcc_branch_ready(rd(gGcc + 0x3300c), false) &&
            diting_gcc_branch_ready(rd(gGcc + 0x274dc), false)) {
            return true;
        }
        sleepUs(10);
    }
    return false;
}

static DitingGeniSpiState gGeniState;
static bool (*gSpiTransfer)(const uint8_t *, uint8_t *, uint32_t);

static uint32_t geniReadIo(void *, unsigned off) { return rd(gSe + off); }
static void geniWriteIo(void *, unsigned off, uint32_t val) { wr(gSe + off, val); }
static uint64_t geniNowIo(void *) { return nowUs(); }
static void geniDelayIo(void *, unsigned us) { sleepUs(us); }
static void geniSelectIo(void *, bool sel) { gpioSet(kPinCs, !sel); }

// Verbatim DitingTouch27 GENI FIFO setup (SPI mode 0, 8 bit, MSB first).
static const char *geniSpiInit(uint32_t hz) {
    if (rd(gSe + 0x040) & DITING_GENI_ACTIVE) return "active firmware transaction";
    if (((rd(gSe + 0x068) >> 8) & 0xffu) != 1) return "no SPI firmware";
    if (rd(gSe + 0x064) & 1u) return "FIFO disabled"; // GENI_IF_DISABLE_RO: TZ hands SE4 to GPI DMA
    uint32_t txDepth = (rd(gSe + 0xe24) >> 16) & 0x3fu;
    uint32_t rxDepth = (rd(gSe + 0xe28) >> 16) & 0x3fu;
    if (txDepth < 4 || rxDepth < 4 ||
        ((rd(gSe + 0xe24) >> 24) & 0x3fu) != 32 || ((rd(gSe + 0xe28) >> 24) & 0x3fu) != 32) {
        return "bad FIFO params";
    }
    gGeniState.tx_depth = txDepth;
    gGeniState.rx_depth = rxDepth;
    wr(gSe + 0xe18, 0);
    wr(gSe + 0x618, 0xffffffffu);
    wr(gSe + 0x648, 0xffffffffu);
    wr(gSe + 0xc44, 0xffffffffu);
    wr(gSe + 0xd44, 0xffffffffu);
    wr(gSe + 0x028, rd(gSe + 0x028) | 0x3u);
    wr(gSe + 0xe30, rd(gSe + 0xe30) | 0x3u);
    wr(gSe + 0x024, 0x7fu);
    wr(gSe + 0x020, 1u);
    wr(gSe + 0x258, rd(gSe + 0x258) & ~1u);
    wr(gSe + 0x810, rxDepth - 3);
    wr(gSe + 0x814, rxDepth - 2);
    wr(gSe + 0x80c, 0);
    wr(gSe + 0xe1c, rd(gSe + 0xe1c) | 0xfu);
    wr(gSe + 0x614, 0x3300003fu);
    wr(gSe + 0x22c, 0);
    wr(gSe + 0x250, 0);
    wr(gSe + 0x224, 0);
    wr(gSe + 0x230, 0);
    wr(gSe + 0x24c, 0);
    wr(gSe + 0x25c, rd(gSe + 0x25c) & ~1u);
    wr(gSe + 0x278, 0);
    wr(gSe + 0x260, 0x0007f8feu);
    wr(gSe + 0x264, 0x000ffefeu);
    wr(gSe + 0x284, 0x0007f8feu);
    wr(gSe + 0x288, 0x000ffefeu);
    wr(gSe + 0x268, 4u);
    wr(gSe + 0x254, 0);
    uint32_t div = (gSeSourceHz + hz - 1) / hz;
    wr(gSe + 0x07c, gSeClockSel & 7u);
    wr(gSe + 0x048, ((div ? div : 1) << 4) | 1u);
    return nullptr;
}

static bool geniTransfer(const uint8_t *tx, uint8_t *rx, uint32_t len) {
    const DitingGeniSpiIo io = {nullptr, geniReadIo, geniWriteIo, geniNowIo, geniDelayIo, geniSelectIo};
    return diting_geni_spi_transfer(&io, &gGeniState, tx, rx, len) == DitingGeniSpiOk;
}

// mayfly FINDINGS: SE4 FIFO is TZ-disabled, so SPI is bit-banged on gpio16-19,
// mode 0, half period in 19.2 MHz timebase ticks (mayfly verified 4).
static uint32_t gBitbangTicks = 4;
static inline void bitbangWait() {
    const uint64_t until = mach_absolute_time() + gBitbangTicks;
    while (mach_absolute_time() < until) {}
}
static void bitbangPins() {
    gpioOutput(kPinCs, true, kPullNone, 6);
    gpioOutput(kPinClk, false, kPullNone, 6);
    gpioOutput(gPinMosi, false, kPullNone, 6);
    gpioConfigure(gPinMiso, 0, kPullNone, 2, false);
}
static bool bitbangTransfer(const uint8_t *tx, uint8_t *rx, uint32_t len) {
    gpioSet(kPinCs, false);
    bitbangWait();
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t out = tx ? tx[i] : 0, in = 0;
        for (int b = 7; b >= 0; --b) {
            gpioSet(gPinMosi, ((out >> b) & 1) != 0);
            bitbangWait();
            gpioSet(kPinClk, true);
            bitbangWait();
            in = uint8_t((in << 1) | (gpioGet(gPinMiso) ? 1 : 0));
            gpioSet(kPinClk, false);
        }
        if (rx) rx[i] = in;
    }
    bitbangWait();
    gpioSet(kPinCs, true);
    return true;
}

static bool brlTransferIo(void *, const uint8_t *tx, uint8_t *rx, unsigned len) {
    return gSpiTransfer && gSpiTransfer(tx, rx, len);
}
static void brlResetIo(void *, bool asserted) { gpioSet(kPinReset, !asserted); }
static void brlSleepIo(void *, unsigned ms) { sleepMs(ms); }
static const PongBrlIo gIo = {nullptr, brlTransferIo, brlResetIo, brlSleepIo};

static PongBrlState gBrl;
static PongBrlInfo gInfo;
static bool gBatchDirty, gBatchDownMask[PONG_BRL_CONTACTS];
static uint32_t gTouchEvents, gBadFrames, gRecoveryRestarts, gChipResets;
static uint32_t gPolls, gPollUs, gPollMaxUs, gFrames, gTouchingUs; // what reading the chip costs, and how often it reports
static volatile uint32_t gReleaseRequested, gResetRequested, gSleepRequested, gWakeRequested, gProxSuppress;
static volatile bool gAsleep;

static void publishFrameLockedAndUnlock(void) {
    uint32_t seq = native_touch_seq;
    native_touch_seq = seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    unsigned cnt = 0;
    if (!__atomic_load_n(&gProxSuppress, __ATOMIC_ACQUIRE)) {
        for (unsigned i = 0; i < PONG_BRL_CONTACTS; ++i) {
            if (!gBrl.contact[i].down) continue;
            native_touch_ids[cnt] = int(i);
            native_touch_xs[cnt] = int(gBrl.contact[i].x);
            native_touch_ys[cnt] = int(gBrl.contact[i].y);
            ++cnt;
        }
    }
    native_touch_count = cnt;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = seq + 2;
    if (cnt > 0) diting_power_note_touch();
    void (*sink)(void *) = gTouchSink;
    void *ctx = gTouchSinkCtx;
    if (gSinkLock) IOLockUnlock(gSinkLock);
    if (sink) sink(ctx);
}

static void publishFrame() {
    if (!gBatchDirty) return;
    gBatchDirty = false;
    memset(gBatchDownMask, 0, sizeof(gBatchDownMask));
    if (gSinkLock) IOLockLock(gSinkLock);
    publishFrameLockedAndUnlock();
}

// Contact state lives in gBrl and is updated by the parser before emit, so the
// lock only guards the publish. A DOWN and UP of one slot inside one batch
// (reset/release path) flushes the DOWN first so fast taps are not lost.
static void emitIo(void *, unsigned type, unsigned id, uint32_t x, uint32_t y) {
    if (id >= PONG_BRL_CONTACTS) return;
    if (type == PongBrlUp && gBatchDownMask[id]) {
        gBrl.contact[id].down = true;
        publishFrame();
        gBrl.contact[id].down = false;
    }
    if (type == PongBrlDown) gBatchDownMask[id] = true;
    gBatchDirty = true;
    if (++gTouchEvents <= 12) {
        IOLog("PONG_TOUCH: %s id=%u x=%u y=%u\n",
              type == PongBrlDown ? "DOWN" : (type == PongBrlMove ? "MOVE" : "UP"), id, x, y);
    }
}

static void releaseAll() {
    pong_brl_release(&gBrl, emitIo, nullptr);
    publishFrame();
}

// A tap or swipe asked for over the USB console, in panel pixels; played by the worker while it leaves the panel alone.
static PongInject gInject;
static volatile uint32_t gInjectRequested;
static void playInjected() {
    const PongInject g = gInject;
    releaseAll();
    const unsigned steps = g.ms / 12 + 1;
    for (unsigned i = 0; i <= steps; ++i) {
        uint32_t x, y;
        pong_inject_point(&g, i, steps, kPanelX, kPanelY, &x, &y);
        auto &c = gBrl.contact[0];
        c.x = x; c.y = y;
        const unsigned type = c.down ? PongBrlMove : PongBrlDown;
        c.down = true;
        emitIo(nullptr, type, 0, x, y);
        publishFrame();
        sleepMs(12);
    }
    releaseAll();
}

static bool brlStart() {
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        const PongBrlResult r = pong_brl_start(&gIo, &gBrl, &gInfo);
        if (r == PongBrlOk) {
            IOLog("PONG_TOUCH: Berlin-D ready patch=%s vid=%02x.%02x.%02x.%02x sensor=%u "
                  "drv=%u sen=%u touch=0x%x cmd=0x%x real=%ux%u spi=%s\n",
                  gInfo.patch_pid, gInfo.patch_vid[0], gInfo.patch_vid[1], gInfo.patch_vid[2],
                  gInfo.patch_vid[3], gInfo.sensor_id, gInfo.drv, gInfo.sen, gInfo.touch_addr,
                  gInfo.cmd_addr, gInfo.real_x, gInfo.real_y,
                  gSpiTransfer == geniTransfer ? "geni" : "gpio");
            return true;
        }
        IOLog("PONG_TOUCH: start attempt=%u fail=%s\n", attempt + 1, pong_brl_reason(r));
        sleepMs(20);
    }
    return false;
}

static IOMemoryMap *mapMmio(uint64_t phys, size_t bytes, bool wc) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, bytes);
    if (!mem) return nullptr;
    IOMemoryMap *m = mem->map(kIOMapAnywhere | (wc ? kIOMapWriteCombineCache : kIOMapInhibitCache));
    mem->release();
    return m;
}

static void stop(const char *why) {
    IOLog("PONG_TOUCH: %s; normal boot continues without touch\n", why);
    thread_terminate(current_thread());
}

static void touchWorker(void *, wait_result_t) {
    gTlmmMap = mapMmio(kTlmmPhys, kTlmmSize, false);
    gGccMap = mapMmio(kGccPhys, kGccSize, false);
    gSeMap = mapMmio(kSePhys, kSeSize, false);
    gCmdDbMap = mapMmio(kCmdDbPhys, kCmdDbSize, true);
    if (!gTlmmMap || !gGccMap || !gSeMap || !gCmdDbMap) return stop("MMIO map failed");
    gTlmm = gTlmmMap->getVirtualAddress();
    gGcc = gGccMap->getVirtualAddress();
    gSe = gSeMap->getVirtualAddress();
    gCmdDb = gCmdDbMap->getVirtualAddress();

    // ts_active pinctrl: gpio20/21, 8 mA, pull-up. Reset held asserted until supplies settle.
    if (!gpioOutput(kPinReset, false, kPullUp, 8) || !gpioConfigure(kPinInt, 0, kPullUp, 8, false))
        return stop("reset/INT GPIO failed");
    if (!suppliesOn()) return stop("supplies failed");

    const char *err = clocksOn() ? geniSpiInit(4000000u) : "clocks failed";
    if (!err &&
        gpioConfigure(gPinMiso, kPinFuncSpi, kPullNone, 6, false) &&
        gpioConfigure(gPinMosi, kPinFuncSpi, kPullNone, 6, false) &&
        gpioConfigure(kPinClk, kPinFuncSpi, kPullNone, 6, false) &&
        gpioOutput(kPinCs, true, kPullNone, 6)) {
        gSpiTransfer = geniTransfer;
    } else {
        IOLog("PONG_TOUCH: GENI unavailable (%s), using GPIO SPI ticks=%u\n", err ? err : "pins", gBitbangTicks);
        bitbangPins();
        gSpiTransfer = bitbangTransfer;
    }
    gBrl.max_x = kPanelX;
    gBrl.max_y = kPanelY;
    bool started = brlStart();
    if (!started && gSpiTransfer == geniTransfer) {
        IOLog("PONG_TOUCH: GENI start failed, retry on GPIO SPI\n");
        bitbangPins();
        gSpiTransfer = bitbangTransfer;
        started = brlStart();
    }
    if (!started) {
        // pinctrl names gpio16 "mosi", hardware SE convention says MISO: try both.
        gPinMiso = 17;
        gPinMosi = 16;
        bitbangPins();
        IOLog("PONG_TOUCH: retry GPIO SPI with MISO=%u MOSI=%u\n", gPinMiso, gPinMosi);
        started = brlStart();
    }
    if (!started) return stop("Berlin-D did not start");

    // Reading keeps its core busy: that is CPU0 (a slow one, always on), not the fast core an app is drawing on.
    thread_bind(cpu_to_processor(0));
    unsigned idle = 0, failures = 0, restarts = 0;
    uint64_t lastTouchUs = 0;
    for (;;) {
        bool restart = __atomic_exchange_n(&gResetRequested, 0u, __ATOMIC_ACQ_REL) != 0;
        if (__atomic_exchange_n(&gReleaseRequested, 0u, __ATOMIC_ACQ_REL)) releaseAll();
        if (__atomic_exchange_n(&gSleepRequested, 0u, __ATOMIC_ACQ_REL) && !gAsleep) {
            if (!pong_brl_sleep(&gIo, &gBrl, &gInfo, emitIo, nullptr))
                IOLog("PONG_TOUCH: sleep command write failed\n");
            publishFrame();
            gAsleep = true;
        }
        if (__atomic_exchange_n(&gWakeRequested, 0u, __ATOMIC_ACQ_REL) && gAsleep) {
            gAsleep = false;
            restart = true;
        }
        if (gAsleep) {
            sleepMs(20);
            continue;
        }
        if (__atomic_load_n(&gInjectRequested, __ATOMIC_ACQUIRE)) {
            playInjected();
            __atomic_store_n(&gInjectRequested, 0u, __ATOMIC_RELEASE);
        }

        if (!gpioGet(kPinInt) || ++idle >= 10) {
            idle = 0;
            const uint64_t beganUs = nowUs();
            const PongBrlPoll pr = pong_brl_poll(&gIo, &gBrl, &gInfo, emitIo, nullptr);
            const uint64_t endedUs = nowUs();
            const uint32_t tookUs = uint32_t(endedUs - beganUs);
            ++gPolls;
            gPollUs += tookUs;
            if (tookUs > gPollMaxUs) gPollMaxUs = tookUs;
            publishFrame();
            if (pr == PongBrlPollEvent) {
                if (endedUs - lastTouchUs < 50000u) { ++gFrames; gTouchingUs += uint32_t(endedUs - lastTouchUs); }
                lastTouchUs = endedUs;
                failures = 0;
                restarts = 0;
            } else if (pr == PongBrlPollIdle) {
                failures = 0;
            } else if (pr == PongBrlPollReset) {
                ++gChipResets;
                IOLog("PONG_TOUCH: chip requested reset\n");
                restart = true;
            } else {
                if (pr == PongBrlPollBad) ++gBadFrames;
                if (++failures >= 3) restart = true;
            }
        }
        if (restart) {
            releaseAll();
            ++gRecoveryRestarts;
            failures = 0;
            if (++restarts > 3 || !brlStart()) return stop("recovery exhausted");
        }
        if (native_touch_count > 0 || (lastTouchUs && (nowUs() - lastTouchUs) < 200000ULL)) {
            sleepMs(1);
        } else {
            sleepMs(4);
        }
    }
}
} // namespace

extern "C" {
void native_touch_set_sink(void (*sink)(void *), void *ctx) {
    if (!gSinkLock) gSinkLock = IOLockAlloc();
    if (gSinkLock) IOLockLock(gSinkLock);
    gTouchSink = sink;
    gTouchSinkCtx = ctx;
    if (gSinkLock) IOLockUnlock(gSinkLock);
}

void pong_touch_request_release(void) { __atomic_store_n(&gReleaseRequested, 1u, __ATOMIC_RELEASE); }

void pong_touch_prox_suppress(bool suppress) {
    const uint32_t prev = __atomic_exchange_n(&gProxSuppress, suppress ? 1u : 0u, __ATOMIC_ACQ_REL);
    if (suppress && !prev) pong_touch_request_release();
}

// Display power hook: off sends the Berlin sleep command, on resets the chip.
void pong_touch_set_display(bool on) {
    __atomic_store_n(on ? &gWakeRequested : &gSleepRequested, 1u, __ATOMIC_RELEASE);
}

unsigned pong_touch_usb_command(const char *commandLine, char *out, unsigned cap) {
    if (!out || cap < 64) return 0;
    const char *p = commandLine ? commandLine : "";
    if (!strncmp(p, "hid ", 4)) p += 4;
    const char *op = nullptr;
    if (!strcmp(p, "release")) { pong_touch_request_release(); op = "release"; }
    else if (!strcmp(p, "reset")) { __atomic_store_n(&gResetRequested, 1u, __ATOMIC_RELEASE); op = "reset"; }
    else if (!strcmp(p, "sleep")) { pong_touch_set_display(false); op = "sleep"; }
    else if (!strcmp(p, "wake")) { pong_touch_set_display(true); op = "wake"; }
    PongInject g;
    if (!op && pong_inject_parse(p, kPanelX, kPanelY, &g)) {
        if (__atomic_load_n(&gInjectRequested, __ATOMIC_ACQUIRE)) op = "busy";
        else { gInject = g; __atomic_store_n(&gInjectRequested, 1u, __ATOMIC_RELEASE); op = "inject"; }
    }
    int n = op ? snprintf(out, cap, "HID status=OK op=%s active=%u\n", op, native_touch_count)
               : snprintf(out, cap,
                          "HID reports=%u events=%u active=%u bad=%u restarts=%u chip_resets=%u asleep=%u "
                          "spi=%s miso=%u sink=%u reads=%u read_us=%u read_max_us=%u reports_per_s=%u usage=hid release|reset|sleep|wake|tap X Y [MS]|swipe X Y X Y MS\n",
                          native_touch_hid_reports, gTouchEvents, native_touch_count, gBadFrames,
                          gRecoveryRestarts, gChipResets, gAsleep ? 1u : 0u,
                          gSpiTransfer == geniTransfer ? "geni" : (gSpiTransfer == bitbangTransfer ? "gpio" : "none"),
                          gPinMiso, gTouchSink != nullptr, gPolls, gPolls ? gPollUs / gPolls : 0, gPollMaxUs,
                          gTouchingUs ? unsigned(gFrames * 1000000ull / gTouchingUs) : 0);
    return n > 0 ? unsigned(n) : 0;
}

// On by default so the first boot has touch; pong_touch=0 disables.
void pong_touch27_start(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("pong_touch", &enabled, sizeof(enabled));
    if (!enabled) return;
    unsigned ticks = 0;
    if (PE_parse_boot_argn("touch_bitbang_ticks", &ticks, sizeof(ticks)) && ticks >= 1 && ticks <= 100)
        gBitbangTicks = ticks;
    unsigned flip = 0;
    if (PE_parse_boot_argn("pong_touch_flip", &flip, sizeof(flip))) gBrl.flip = flip & 3;
    if (!gSinkLock) gSinkLock = IOLockAlloc();
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(touchWorker, nullptr, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
        IOLog("PONG_TOUCH: Goodix Berlin-D SPI touch worker started\n");
    }
}
}
