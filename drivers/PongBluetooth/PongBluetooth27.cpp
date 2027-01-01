// SPDX-License-Identifier: APSL-2.0
/*
 * The Bluetooth half of pong's QCA6490, over its UART: power, clocks, the UART, the bring-up (PongBtChip.h) and the
 * IORegistry service bluetoothd looks for. PongBtHost.c carries the packets from there on. README.md has the rest.
 *
 * Registers and their order: hakios-mayfly drivers/bluetooth/hakios.qca6490bt.c (APSL 2.0; ran on the same SoC, UART and
 * chip) and HakiOS drivers/board/bt_wcn6750.c (APSL 2.0), after Linux's qcom_geni_serial.c and gcc-sm8450.c.
 * Wiring: pong's live fdt, qcom,qup_uart@894000 and bt_qca6490.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/errno.h>
#include "DitingPlatformResources.h"
#include "PongFwPack.h"
#include "QcomRpmh.h"
#include "PongBt.h"
#include "PongBtChip.h"

namespace {
// Kept for the console too: the system log has long rolled over by the time it is asked. No line of it holds an address.
char gLog[3072];
unsigned gLogged;
__attribute__((format(printf, 1, 2))) void SAY(const char *format, ...) {
    char line[256];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof(line), format, list);
    va_end(list);
    IOLog("PongBluetooth: %s", line);
    // shortcut: one writer at a time (the bring-up, then the carrying thread), and full is full; a ring when later lines matter
    const unsigned length = static_cast<unsigned>(strlen(line));
    if (gLogged + length < sizeof(gLog)) {
        memcpy(gLog + gLogged, line, length + 1);
        __atomic_store_n(&gLogged, gLogged + length, __ATOMIC_RELEASE);
    }
}
const char *volatile gWhere = "not started", *volatile gWrong;

constexpr unsigned kPinCts = 76, kPinRfr = 77, kPinTx = 78, kPinRx = 79, kPinWlanEn = 80, kPinBtEn = 81, kPinSwCtrl = 82, kPinXo = 204;
constexpr uint32_t kFuncQup20 = 1, kPullNone = 0, kPullDown = 1, kPullUp = 3, kPinOutput = 1u << 9;

volatile uint8_t *gTlmm, *gGcc, *gSe, *gQup, *gCmdDb;
uint32_t gTxDepth, gRxDepth;
uint8_t gAddress[6];
IOService *gService;
pong_bt_chip gChip;

uint32_t rd(volatile uint8_t *base, uint32_t offset) {
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(base + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
}
void wr(volatile uint8_t *base, uint32_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
    __asm__ volatile("dsb oshst" ::: "memory");
}
uint64_t nowUs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
volatile uint8_t *mapRegisters(uint64_t physical, uint64_t bytes) {
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    if (!memory) return nullptr;
    IOMemoryMap *map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    return map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;  // kept: the driver never unloads
}

/* ---- pins ---- */

uint32_t pinBase(unsigned pin) { return 0x100000u + 0x1000u * pin; }
bool pinReads(unsigned pin) { return rd(gTlmm, pinBase(pin) + 4) & 1; }
void pinConfigure(unsigned pin, uint32_t low) {
    const uint32_t old = rd(gTlmm, pinBase(pin));
    // An EGPIO pad (bit 11) belongs to the sensor side until bit 12 claims it: gpio204 is one (DitingWifiPlatform.cpp).
    wr(gTlmm, pinBase(pin), (old & ~0x3ffu) | low | ((old & (1u << 11)) ? 1u << 12 : 0));
}
void pinDrive(unsigned pin, bool high) {
    wr(gTlmm, pinBase(pin) + 4, high ? 2 : 0);
    pinConfigure(pin, (rd(gTlmm, pinBase(pin)) & 0x1c3u) | kPinOutput);     // its pull and drive strength kept, function 0
    wr(gTlmm, pinBase(pin) + 4, high ? 2 : 0);
}

/* ---- supplies: the chip's, shared with its Wi-Fi half ---- */

/*
 * bt_qca6490's qcom,bt-vdd-*-config minima. RPMh keeps one vote per rail for the whole of this kernel, so these are the
 * very votes DitingWifi makes for the same rails (its millivolts come from the cnss node, whose minima are equal), and
 * NOTHING HERE EVER VOTES ONE DOWN: Bluetooth is switched off by BT_EN alone, and the Wi-Fi keeps its power.
 */
struct Rail { const char *name; uint32_t millivolts; };
constexpr Rail kRails[] = {
    {"smpb10", 1800},   // vdd-io
    {"smpe2", 1012},    // the Wi-Fi's vdd-wlan-aon: not in the Bluetooth node, but mayfly had it on when this chip answered
    {"smpb11", 966},    // vdd-aon, -dig, -rfa-0p8, -rfacmn
    {"smpc1", 1900},    // vdd-rfa1
    {"smpb12", 1350},   // vdd-rfa2
    {"ldoe7", 2800},    // vdd-asd, the antenna switch
};

bool suppliesOn() {
    diting_rpmh_init();
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(0x20000));
    if (!copy) return false;
    for (uint32_t i = 0; i < 0x20000; i += 4) {
        const uint32_t word = rd(gCmdDb, i);
        memcpy(copy + i, &word, 4);
    }
    bool ok = true;
    for (const Rail &rail : kRails) {
        QcomRpmhResource resource = {};
        if (qcom_cmd_db_find(copy, 0x20000, rail.name, &resource) || ((resource.address >> 16) & 7) != 4) {
            SAY("supply %s is not in the command database\n", rail.name);
            ok = false;
            break;
        }
        const uint32_t addresses[2] = {resource.address, resource.address + 4}, values[2] = {rail.millivolts, 1};
        if (!diting_rpmh_vote_many(addresses, values, 2)) {
            SAY("supply %s: the vote failed\n", rail.name);
            ok = false;
            break;
        }
    }
    IOFreeData(copy, 0x20000);
    return ok;
}

/*
 * BT_EN low then high, as Qualcomm's btpower.c does beside the Wi-Fi: with WLAN_EN low the chip's own regulators get
 * 100 ms to discharge first, and the crystal's latch (gpio204) is held over the edge. The Wi-Fi's enableWlan() uses
 * the same latch, so both hold the shared lock.
 */
bool chipOn() {
    if (!diting_wcn_power_lock()) return false;
    pinDrive(kPinBtEn, false);
    IOSleep(50);
    if (!pinReads(kPinWlanEn)) IOSleep(100);
    pinDrive(kPinXo, true);
    IODelay(200);
    pinDrive(kPinBtEn, true);
    IOSleep(5);
    pinDrive(kPinXo, false);
    diting_wcn_power_unlock();
    IOSleep(100);
    SAY("BT_EN high (WLAN_EN %u); SW_CTRL reads %u, CTS %u\n", pinReads(kPinWlanEn), pinReads(kPinSwCtrl), pinReads(kPinCts));
    return true;
}

/* ---- clocks: serial engine 20 is engine 5 of the third QUP wrapper (gcc_qupv3_wrap2_s5) ---- */

constexpr uint32_t kVoteCore = 1u << 0, kVoteSAhb = 1u << 1, kVoteMAhb = 1u << 2, kVoteCore2x = 1u << 3, kVoteSe20 = 1u << 9;
constexpr uint32_t kSe20Cbcr = 0x2e610, kSe20Cmd = 0x2e618, kSe20Cfg = 0x2e61c, kSe20M = 0x2e620, kSe20N = 0x2e624, kSe20D = 0x2e628,
                   kSe20Dfsr = 0x2e62c, kSe20PerfCfg = 0x2e634, kSe20PerfM = 0x2e674, kSe20PerfN = 0x2e6b4;

uint32_t rootRate(uint32_t cfg, uint32_t m, uint32_t notNMinusM) {
    static const uint32_t parent[8] = {19200000, 600000000, 0, 0, 0, 0, 300000000, 0};
    uint64_t hz = parent[(cfg >> 8) & 7];
    if (cfg & 0x1f) hz = hz * 2 / ((cfg & 0x1f) + 1);
    if ((cfg >> 12) & 3) {
        const uint32_t n = (~notNMinusM & 0xffff) + (m & 0xffff);
        if (n) hz = hz * (m & 0xffff) / n;
    }
    return static_cast<uint32_t>(hz);
}

/* The engine's clock for BAUD: its rate, and which preset it is. In DFS mode the engine picks a preset and the root's own
 * registers are not looked at; else the root is set (GPLL0 even, 300 MHz, times m/n: gcc-sm8450.c's table). */
bool engineClock(uint32_t baud, uint32_t oversampling, uint32_t *hz, uint32_t *select) {
    const uint32_t wanted = baud * oversampling;
    *hz = *select = 0;
    if (rd(gGcc, kSe20Dfsr) & 1) {
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t rate = rootRate(rd(gGcc, kSe20PerfCfg + 4 * i), rd(gGcc, kSe20PerfM + 4 * i), rd(gGcc, kSe20PerfN + 4 * i));
            if (rate && rate % wanted == 0 && (!*hz || rate < *hz)) {
                *hz = rate;
                *select = i;
            }
        }
        if (!*hz) SAY("no preset clock divides down to %u baud\n", baud);
        return *hz != 0;
    }
    const bool fast = baud == PONG_BT_FAST_BAUD;
    const uint32_t m = fast ? 4 : 384, n = fast ? 25 : 15625;      // 48 MHz, 7.3728 MHz
    wr(gGcc, kSe20M, m);
    wr(gGcc, kSe20N, ~(n - m) & 0xffff);
    wr(gGcc, kSe20D, ~n & 0xffff);
    wr(gGcc, kSe20Cfg, (rd(gGcc, kSe20Cfg) & ~0x371fu) | 6u << 8 | 2u << 12);
    wr(gGcc, kSe20Cmd, rd(gGcc, kSe20Cmd) | 1);
    for (unsigned i = 0; i < 50 && (rd(gGcc, kSe20Cmd) & 1); ++i) IOSleep(1);
    if (rd(gGcc, kSe20Cmd) & 1) {
        SAY("the engine's clock does not take its configuration (%#x)\n", rd(gGcc, kSe20Cmd));
        return false;
    }
    *hz = fast ? 48000000 : 7372800;
    return *hz % wanted == 0;
}

bool clocksOn() {
    if (!diting_gcc_qup2_vote_update(kVoteCore | kVoteCore2x | kVoteMAhb | kVoteSAhb | kVoteSe20, 0)) return false;
    wr(gGcc, kSe20Cmd, rd(gGcc, kSe20Cmd) | 2);     // ROOT_EN
    for (unsigned i = 0; i < 50; ++i) {
        if (!(rd(gGcc, kSe20Cbcr) & (1u << 31))) return true;
        IOSleep(1);
    }
    // Its registers would hang the bus.
    SAY("the engine's clock stays off (cbcr %#x, root %#x): the engine is not touched\n", rd(gGcc, kSe20Cbcr), rd(gGcc, kSe20Cmd));
    return false;
}

/* ---- the UART: a GENI serial engine in FIFO mode, polled ---- */

enum : uint32_t {
    GeniForceDefault = 0x20, GeniOutputCtrl = 0x24, GeniCgcCtrl = 0x28, GeniStatus = 0x40, GeniMClk = 0x48, GeniSClk = 0x4c,
    GeniIfDisable = 0x64, GeniFwRevision = 0x68, GeniClkSel = 0x7c, UartLoopback = 0x22c, GeniByteGran = 0x254, GeniDmaMode = 0x258,
    UartTxTransCfg = 0x25c, GeniTxPacking0 = 0x260, GeniTxPacking1 = 0x264, UartTxWordLen = 0x268, UartTxStopLen = 0x26c,
    UartTxTransLen = 0x270, UartRxTransCfg = 0x280, GeniRxPacking0 = 0x284, GeniRxPacking1 = 0x288, UartRxWordLen = 0x28c,
    UartRxStale = 0x294, UartTxParity = 0x2a4, UartRxParity = 0x2a8, UartManualRfr = 0x2ac, GeniMCmd = 0x600, GeniMCtrl = 0x604,
    GeniMIrq = 0x610, GeniMIrqEn = 0x614, GeniMClear = 0x618, GeniSCmd = 0x630, GeniSCtrl = 0x634, GeniSIrq = 0x640,
    GeniSIrqEn = 0x644, GeniSClear = 0x648, GeniTxFifo = 0x700, GeniRxFifo = 0x780, GeniTxStatus = 0x800, GeniRxStatus = 0x804,
    GeniTxWatermark = 0x80c, GeniRxWatermark = 0x810, GeniRfrWatermark = 0x814, DmaTxClear = 0xc44, DmaRxClear = 0xd44,
    GsiEventEn = 0xe18, SeIrqEn = 0xe1c, SeHwParam0 = 0xe24, SeHwParam1 = 0xe28, DmaGeneralCfg = 0xe30,
};
constexpr uint32_t kStart = 1u << 27, kCancel = 1u << 2, kAbort = 1u << 1, kCancelled = 1u << 4, kAborted = 1u << 5;

/*
 * The registers as they stood at three moments, for the console: read there they would hang the bus once the clock is off.
 * A pin is its configuration, and in the lowest hex digit its level.
 */
struct Moment { const char *name; bool taken; uint32_t value[26]; } gMoments[] = {{"found", false, {}}, {"loopback", false, {}}, {"chip", false, {}}};
char gBack[2 * 11 + 1];         // what came back in the loopback, in hex: the driver's own pattern when all is well
void snapshot(unsigned which) {
    Moment &moment = gMoments[which];
    static const uint32_t gcc[] = {kSe20Cbcr, kSe20Cmd, kSe20Cfg, kSe20Dfsr},
        se[] = {GeniFwRevision, GeniIfDisable, GeniDmaMode, GeniStatus, GeniMClk, GeniSClk, GeniClkSel, GeniOutputCtrl, UartLoopback,
                GeniMIrq, GeniSIrq, GeniTxStatus, GeniRxStatus, GeniMCmd, GeniSCmd, GsiEventEn, UartManualRfr};
    unsigned n = 0;
    for (const uint32_t offset : gcc) moment.value[n++] = rd(gGcc, offset);
    for (const uint32_t offset : se) moment.value[n++] = rd(gSe, offset);
    for (unsigned pin = kPinCts; pin <= kPinRx; ++pin) moment.value[n++] = rd(gTlmm, pinBase(pin)) << 4 | (pinReads(pin) ? 1 : 0);
    moment.value[n++] = rd(gQup, 4);
    static_assert(sizeof(gcc) / 4 + sizeof(se) / 4 + 5 == sizeof(moment.value) / 4, "one value for each register");
    __atomic_store_n(&moment.taken, true, __ATOMIC_RELEASE);
}
unsigned momentsText(char *out, unsigned room) {
    unsigned used = 0;
    for (const Moment &moment : gMoments) {
        if (!__atomic_load_n(&moment.taken, __ATOMIC_ACQUIRE)) continue;
        const uint32_t *v = moment.value;
        const int n = snprintf(out + used, room - used,
            "BT_UART at=%s clk=%s cbcr=%#x root=%#x cfg=%#x dfsr=%#x proto=%u fw=%#x if_disable=%#x dma_mode=%#x status=%#x mclk=%#x sclk=%#x "
            "clk_sel=%u out=%#x loop=%u m_irq=%#x s_irq=%#x tx_fifo=%#x rx_fifo=%#x m_cmd=%#x s_cmd=%#x gsi=%#x rfr=%#x "
            "cts=%#x rts=%#x tx=%#x rx=%#x qup=%#x\n",
            moment.name, v[0] >> 31 ? "OFF" : "on", v[0], v[1], v[2], v[3], v[4] >> 8 & 0xff, v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11],
            v[12], v[13], v[14], v[15], v[16], v[17], v[18], v[19], v[20], v[21], v[22], v[23], v[24], v[25]);
        if (n < 0 || static_cast<unsigned>(n) >= room - used) break;
        used += static_cast<unsigned>(n);
    }
    const int n = snprintf(out + used, room - used, "BT_LOOPBACK sent=55aa0180c33cff00123456 back=%s\n", gBack[0] ? gBack : "nothing");
    return n < 0 || static_cast<unsigned>(n) >= room - used ? used : used + static_cast<unsigned>(n);
}

bool engineReady() {
    const uint32_t revision = rd(gSe, GeniFwRevision), param0 = rd(gSe, SeHwParam0), param1 = rd(gSe, SeHwParam1);
    snapshot(0);
    gTxDepth = param0 >> 16 & 0x3f;
    gRxDepth = param1 >> 16 & 0x3f;
    SAY("engine: QUP %#x, firmware %#x, FIFOs %u and %u words, status %#x\n", rd(gQup, 4), revision, gTxDepth, gRxDepth, rd(gSe, GeniStatus));
    if ((revision >> 8 & 0xff) != 2 || (rd(gSe, GeniIfDisable) & 1) || gTxDepth < 4 || gRxDepth < 4) {
        SAY("the engine is no UART with a FIFO: left alone\n");
        return false;
    }
    return true;
}

uint32_t gWord;
unsigned gWordBytes;

/* The read stopped, the FIFO emptied, reading again. Waited for: a read started over one still going is refused. */
void restartRx() {
    wr(gSe, GeniSCtrl, kCancel);
    for (unsigned i = 0; i < 1000 && !(rd(gSe, GeniSIrq) & kCancelled); ++i) IODelay(10);
    if (rd(gSe, GeniStatus) & (1u << 12)) {
        wr(gSe, GeniSCtrl, kAbort);
        for (unsigned i = 0; i < 1000 && !(rd(gSe, GeniSIrq) & kAborted); ++i) IODelay(10);
    }
    for (unsigned i = 0; i < 256 && (rd(gSe, GeniRxStatus) & 0x1ffffff); ++i) (void)rd(gSe, GeniRxFifo);
    wr(gSe, GeniSClear, ~0u);
    gWordBytes = 0;
    wr(gSe, GeniSCmd, kStart);
}

bool hostBaud(void *, uint32_t baud) {
    const uint32_t oversampling = rd(gQup, 4) >= 0x20050000 ? 16 : 32;      // from QUP 2.5 on
    uint32_t hz, select;
    if (!engineClock(baud, oversampling, &hz, &select)) return false;
    const uint32_t divider = hz / (baud * oversampling);
    wr(gSe, GeniClkSel, select);
    wr(gSe, GeniMClk, divider << 4 | 1);
    wr(gSe, GeniSClk, divider << 4 | 1);
    restartRx();
    SAY("line at %u baud: %u Hz / %u / %u\n", baud, hz, divider, oversampling);
    return true;
}

void uartSetup() {
    wr(gSe, GsiEventEn, 0);
    wr(gSe, GeniMClear, ~0u); wr(gSe, GeniSClear, ~0u); wr(gSe, DmaTxClear, ~0u); wr(gSe, DmaRxClear, ~0u);
    wr(gSe, GeniCgcCtrl, rd(gSe, GeniCgcCtrl) | 0x7f);
    wr(gSe, DmaGeneralCfg, rd(gSe, DmaGeneralCfg) | 0xf);
    wr(gSe, GeniOutputCtrl, 0x7f);
    wr(gSe, GeniForceDefault, 1);
    wr(gSe, GeniDmaMode, rd(gSe, GeniDmaMode) & ~1u);
    wr(gSe, GeniRxWatermark, 2);
    wr(gSe, GeniRfrWatermark, gRxDepth - 2);        // RFR holds the chip back before the FIFO is full
    wr(gSe, GeniTxWatermark, 0);
    // The status bits follow these enables; SPI 587 itself is never enabled at the GIC.
    wr(gSe, SeIrqEn, 0xf);
    wr(gSe, GeniMIrqEn, 0x3fc0007f);
    wr(gSe, GeniSIrqEn, 0x0f001e37);
    // 8 bits, 4 to a word, least significant first (geni_se_config_packing)
    wr(gSe, GeniTxPacking0, 0x4380e); wr(gSe, GeniTxPacking1, 0xc3e0e);
    wr(gSe, GeniRxPacking0, 0x4380e); wr(gSe, GeniRxPacking1, 0xc3e0e);
    wr(gSe, GeniByteGran, 0);
    wr(gSe, UartRxStale, 10 * 16);
    wr(gSe, UartTxTransCfg, 0);                     // no parity, CTS honoured
    wr(gSe, UartRxTransCfg, 0);
    wr(gSe, UartTxParity, 0); wr(gSe, UartRxParity, 0);
    wr(gSe, UartTxWordLen, 8); wr(gSe, UartRxWordLen, 8);
    wr(gSe, UartTxStopLen, 0);
    wr(gSe, UartManualRfr, 0);
}

/* All of it out, or false when the chip's CTS holds it for a second (the transfer cancelled then) */
bool sendBytes(void *, const uint8_t *bytes, unsigned length) {
    unsigned at = 0;
    uint64_t moved = nowUs();
    wr(gSe, GeniMClear, ~0u);
    wr(gSe, UartTxTransLen, length);
    wr(gSe, GeniMCmd, kStart);
    for (;;) {
        for (uint32_t used = rd(gSe, GeniTxStatus) & 0xfffffff; at < length && used < gTxDepth; ++used) {
            uint32_t word = 0;
            for (unsigned i = 0; i < 4 && at < length; ++i) word |= static_cast<uint32_t>(bytes[at++]) << (8 * i);
            wr(gSe, GeniTxFifo, word);
            moved = nowUs();
        }
        if (at == length && (rd(gSe, GeniMIrq) & 1)) {
            wr(gSe, GeniMClear, ~0u);
            return true;
        }
        const uint64_t waited = nowUs() - moved;
        if (waited > 1000000) break;
        if (waited < 2000) IODelay(20); else IOSleep(1);
    }
    SAY("sending stuck after %u of %u bytes: irq %#x, status %#x, CTS %u\n", at, length, rd(gSe, GeniMIrq), rd(gSe, GeniStatus), pinReads(kPinCts));
    for (uint32_t control = kCancel; control >= kAbort; control >>= 1) {
        wr(gSe, GeniMCtrl, control);
        for (unsigned i = 0; i < 100 && !(rd(gSe, GeniMIrq) & (kCancelled | kAborted)); ++i) IODelay(10);
        if (rd(gSe, GeniMIrq) & (kCancelled | kAborted)) break;
    }
    wr(gSe, GeniMClear, ~0u);
    return false;
}

volatile bool gKicked, gKickable;       // gKickable: receive() waits for a packet's first byte, which a kick may cut short

/*
 * The next byte. shortcut: polled -- 20 us apart for 2 ms, then every 1 ms, every 5 ms after a second of silence; RFR
 * keeps the chip from overrunning the FIFO meanwhile. Take SPI 587 through armcpu_spi_attach when idle power or A2DP
 * needs it.
 */
bool nextByte(void *, uint8_t *byte, unsigned ms) {
    static uint64_t heard;
    const uint64_t began = nowUs();
    for (;;) {
        if (gWordBytes) {
            *byte = static_cast<uint8_t>(gWord);
            gWord >>= 8;
            --gWordBytes;
            return true;
        }
        const uint32_t status = rd(gSe, GeniRxStatus), words = status & 0x1ffffff;
        if (words) {
            const unsigned valid = status >> 28 & 7;
            gWord = rd(gSe, GeniRxFifo);
            gWordBytes = words == 1 && (status & (1u << 31)) && valid && valid < 4 ? valid : 4;
            heard = nowUs();
            continue;
        }
        const uint64_t at = nowUs(), waited = at - began;
        if (gKickable && gKicked) return false;
        if (waited >= ms * 1000ull) return false;
        if (waited < 2000 && at - heard < 2000) {
            IODelay(20);
        } else {
            assert_wait_timeout((event_t)&gKicked, THREAD_UNINT, at - heard < 1000000 ? 1 : 5, 1000 * NSEC_PER_USEC);
            thread_block(THREAD_CONTINUE_NULL);
        }
    }
}

/* The engine's own loopback, before the chip has power: says whether engine, clock and rate are right. It stops nothing. */
bool loopback() {
    static const uint8_t pattern[] = {0x55, 0xaa, 0x01, 0x80, 0xc3, 0x3c, 0xff, 0x00, 0x12, 0x34, 0x56};
    wr(gSe, UartLoopback, 3);
    restartRx();        // only now: until here it read an unconnected pin (gpio79 pulled low), which is one long break
    bool good = sendBytes(nullptr, pattern, sizeof(pattern));
    unsigned back = 0;
    int at = 0;
    for (uint8_t byte; back < sizeof(pattern) && nextByte(nullptr, &byte, 200); ++back) {
        good &= byte == pattern[back];
        at += snprintf(gBack + at, sizeof(gBack) - at, "%02x", byte);
    }
    good &= back == sizeof(pattern);
    snapshot(1);
    wr(gSe, UartLoopback, 0);
    restartRx();
    SAY("the UART's own loopback: %s\n", good ? "good" : "FAILED");
    return good;
}

/* ---- the bring-up's hands ---- */

bool restart(void *) {
    return suppliesOn() && hostBaud(nullptr, PONG_BT_ROM_BAUD) && chipOn() && (restartRx(), true);
}
void ready(void *, bool on) {
    wr(gSe, UartManualRfr, on ? 0 : 1u << 31 | 1u << 1);
    wr(gSe, UartTxTransCfg, on ? 0 : 1u << 1);
}
void sleepMs(void *, unsigned ms) { IOSleep(ms); }
bool load(void *, const char *name, uint8_t **data, uint32_t *size) {
    size_t bytes = 0;
    if (pong_fwpack_load(name, data, &bytes)) return false;
    *size = static_cast<uint32_t>(bytes);
    return true;
}
void unload(void *, uint8_t *data, uint32_t size) { IOFreeData(data, size); }
void logLine(void *, const char *line) { SAY("%s\n", line); }

const pong_bt_io kIo = {nullptr, restart, sendBytes, nextByte, hostBaud, ready, sleepMs, load, unload, logLine};

/* ---- handed to Darwin (called by PongBtHost.c's one thread) ---- */

int controllerSend(const uint8_t *h4, unsigned length) { return pong_bt_send(&kIo, &gChip, h4, length) ? 0 : EIO; }
int controllerReceive(uint8_t *h4, unsigned room, unsigned ms) {
    gKickable = true;
    // (a kick cuts short only the wait for the first byte: nextByte looks for bytes before it looks at the kick)
    uint8_t first;
    const bool any = nextByte(nullptr, &first, ms);
    gKickable = gKicked = false;
    if (!any) return 0;
    gWord = gWord << 8 | first;             // put back: at most 3 bytes are left of the word it came from
    ++gWordBytes;
    return pong_bt_receive(&kIo, &gChip, h4, room, 1, false);
}
void controllerKick() {
    gKicked = true;
    thread_wakeup((event_t)&gKicked);
}
const pong_bt_controller kController = {"the QCA6490", controllerSend, controllerReceive, controllerKick};

/* ---- the address ---- */

bool chosenAddress(const char *name, uint8_t out[6]) {
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty(name)) : nullptr;
    const bool found = data && data->getLength() == 6;
    if (found) memcpy(out, data->getBytesNoCopy(), 6);
    OSSafeReleaseNULL(chosen);
    return found && pong_bt_address_ok(out);
}

/* The one the loader was given, else one made from the Wi-Fi's software-assigned one. Never made up otherwise. */
bool findAddress() {
    uint8_t wifi[6];
    const char *from = "/chosen mac-address-bluetooth0";
    if (!chosenAddress("mac-address-bluetooth0", gAddress)) {
        if (!chosenAddress("mac-address-wifi0", wifi) || !pong_bt_address_from_wifi(wifi, gAddress)) return false;
        from = "the Wi-Fi's (locally administered)";
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            chosen->setProperty("mac-address-bluetooth0", gAddress, 6);     // MobileGestalt's: the same in both places
            chosen->release();
        }
    }
    SAY("address from %s\n", from);
    return true;
}

void powerOff() {
    pinDrive(kPinBtEn, false);      // BT_EN alone: the rails and WLAN_EN are the Wi-Fi's too
    (void)diting_gcc_qup2_vote_update(0, kVoteSe20);
    SAY("BT_EN low; the supplies stay as they are\n");
}

/* The Wi-Fi's cold start drops WLAN_EN and raises the shared supplies: this half stays off until that is over. */
void waitForWifi() {
    if (diting_wifi_settled()) return;
    gWhere = "waiting for the Wi-Fi";
    SAY("waiting for the Wi-Fi to settle\n");
    unsigned waited = 0;
    for (; !diting_wifi_settled(); waited += 100) IOSleep(100);
    SAY("the Wi-Fi settled after %u ms\n", waited);
}

void run(void *, wait_result_t) {
    unsigned level = 0, baud = PONG_BT_FAST_BAUD, clearCoex = 0;
    PE_parse_boot_argn("pong_bt", &level, sizeof(level));
    PE_parse_boot_argn("pong_bt_baud", &baud, sizeof(baud));
    PE_parse_boot_argn("pong_bt_coex161", &clearCoex, sizeof(clearCoex));
    const char *wrong = nullptr;
    bool powered = false;
    gWhere = "mapping registers";
    gTlmm = mapRegisters(0x0f000000, 0x300000);
    gGcc = mapRegisters(0x00100000, 0x70000);
    gSe = mapRegisters(0x00894000, 0x4000);
    gQup = mapRegisters(0x008c0000, 0x2000);
    gCmdDb = mapRegisters(0x80860000, 0x20000);
    if (!gTlmm || !gGcc || !gSe || !gQup || !gCmdDb) {
        wrong = "the registers cannot be mapped";
    } else if (level >= 2 && !findAddress()) {
        wrong = "no address: neither /chosen mac-address-bluetooth0 nor a Wi-Fi address to make one from";
    } else if (level >= 3 && (pong_bt_host_listen() || pong_bt_publish())) {   // before the wait: bluetoothd looks for its transport once per process
        wrong = "the service bluetoothd looks for cannot be made";
    } else if (waitForWifi(), gWhere = "clocks and serial engine", !clocksOn() || !engineReady()) {
        wrong = "the serial engine cannot be used";
    } else {
        uartSetup();
        gWhere = "UART loopback";
        if (!hostBaud(nullptr, PONG_BT_ROM_BAUD)) {
            wrong = "the UART's clock cannot be set";
        } else {
            (void)loopback();       // says how it went; the chip's own answer, which must pass checks, decides
            pinConfigure(kPinCts, kFuncQup20 << 2 | kPullNone);     // qupv3_se20_cts, _rts, _tx, _rx_active
            pinConfigure(kPinRfr, kFuncQup20 << 2 | kPullDown);
            pinConfigure(kPinTx, kFuncQup20 << 2 | kPullUp);
            pinConfigure(kPinRx, kFuncQup20 << 2 | kPullNone);
            powered = true;
            gWhere = "chip bring-up";
            wrong = pong_bt_bring_up(&kIo, &gChip, baud, level >= 2 ? gAddress : nullptr, clearCoex != 0);
            snapshot(2);
        }
    }
    if (!wrong && level >= 2) {
        SAY("HCI is up: %s, %s, line %u baud (in-band sleep: %u wakes, %u sleeps)\n", gChip.patch, gChip.nvm, gChip.baud, gChip.wakes, gChip.sleeps);
        if (level >= 3 && pong_bt_host_start(&kController)) wrong = "the side bluetoothd talks to cannot be made";
    }
    if (!wrong) gWhere = level >= 3 ? "handed to bluetoothd" : "checked, powered off";
    gWrong = wrong;
    if (wrong) {
        SAY("STOPPED: %s\n", wrong);
        pong_bt_unpublish();
    }
    if (powered && (wrong || level < 3)) powerOff();
    __atomic_store_n(&pong_bt_state, wrong ? -1 : level >= 3 ? 2 : 3, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
    thread_block(THREAD_CONTINUE_NULL);
}
}

extern "C" void pong_bt_start(void) {
    unsigned level = 0;
    if (!PE_parse_boot_argn("pong_bt", &level, sizeof(level)) || level < 1 || level > 3) return;
    int off = 0;
    if (!__atomic_compare_exchange_n(&pong_bt_state, &off, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    thread_t thread = nullptr;
    if (!pong_bt_host_init() && kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else __atomic_store_n(&pong_bt_state, -1, __ATOMIC_RELEASE);
}

/* USB console: `bluetooth` (state, step, last failure, counters; never an address or a name), `bluetooth log` (the bring-up's lines) */
extern "C" unsigned pong_bt_usb_command(const char *line, char *out, unsigned room) {
    if (room < 2) return 0;
    int n;
    if (!strcmp(line, "bluetooth log")) {
        const unsigned have = __atomic_load_n(&gLogged, __ATOMIC_ACQUIRE);
        n = snprintf(out, room, "%.*s", static_cast<int>(have), have ? gLog : "");
        if (!have) n = snprintf(out, room, "BT_LOG empty: pong_bt is off, or nothing was said yet\n");
    } else {
        unsigned level = 0;
        PE_parse_boot_argn("pong_bt", &level, sizeof(level));
        const int state = __atomic_load_n(&pong_bt_state, __ATOMIC_ACQUIRE);
        const pong_bt_chip &c = gChip;
        n = snprintf(out, room,
            "BT_STATUS pong_bt=%u state=%s(%d) where=\"%s\" chip_step=\"%s\" failed=\"%s\"\n"
            "BT_CHIP product=%#x soc=%#x rom=%#x board=%#x baud=%u patch=%s nvm=%s segment=%u/%u\n"
            "BT_HCI events=%u errors=%u last_error_of=%#06x last_error_status=%#04x wakes=%u sleeps=%u skipped=%u lost=%u\n",
            level, state == 0 ? "OFF" : state == 1 ? "STARTING" : state == 2 ? "UP" : state == 3 ? "CHECKED" : "FAILED", state,
            gWhere, c.step ? c.step : "none", gWrong ? gWrong : "no", c.version.product, c.version.soc_id, c.version.rom, c.board,
            c.baud, c.patch[0] ? c.patch : "none", c.nvm[0] ? c.nvm : "none", c.segment, c.segments, c.events, c.errors, c.error_of,
            c.error_status, c.wakes, c.sleeps, c.skipped, c.lost);
        if (n > 0 && static_cast<unsigned>(n) < room) n += static_cast<int>(pong_bt_host_text(out + n, room - n));
        if (n > 0 && static_cast<unsigned>(n) < room) n += static_cast<int>(momentsText(out + n, room - n));
    }
    return n < 0 ? 0 : static_cast<unsigned>(n) < room ? static_cast<unsigned>(n) : room - 1;
}

/* A plain IOService: bluetoothd finds it by name (IOServiceNameMatching) and reads properties only, so it needs no class. */
extern "C" int pong_bt_publish(void) {
    const uint32_t encoding = 3 /* "H4BC" */, speed = PONG_BT_FAST_BAUD;
    IOService *platform = IOService::getPlatform(), *service = OSTypeAlloc(IOService);
    if (!platform || !service || !service->init()) {
        OSSafeReleaseNULL(service);
        return ENOMEM;
    }
    service->setName("bluetooth");
    service->setProperty("local-mac-address", gAddress, sizeof(gAddress));
    service->setProperty("transport-encoding", const_cast<uint32_t *>(&encoding), sizeof(encoding));
    service->setProperty("transport-speed", const_cast<uint32_t *>(&speed), sizeof(speed));
    if (!service->attach(platform)) {
        service->release();
        return ENXIO;
    }
    if (!service->start(platform)) {
        service->detach(platform);
        service->release();
        return ENXIO;
    }
    service->registerService();
    gService = service;
    SAY("service \"bluetooth\" registered (H4BC)\n");
    return 0;
}

extern "C" void pong_bt_unpublish(void) {
    if (gService) gService->terminate(kIOServiceSynchronous);
    OSSafeReleaseNULL(gService);
}
