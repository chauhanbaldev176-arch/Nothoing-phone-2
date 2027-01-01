// SPDX-License-Identifier: BSD-2-Clause-Patent
// Camera M1 probe for Nothing Phone (2) "pong" (SM8475 / Titan 680 v1.1).
// Reuses verified SM8475 CAM_CC (0x0ade0000) & CCI (0x0ac15000 / 0x0ac16000) sequences from refs/zizhan.
//   pong_cam=0 : off
//   pong_cam=1 : (default) read-only TLMM & camcc mapping probe (zero writes)
//   pong_cam=2 / console "camera id" : power titan_top_gdsc + CCI0/1 + MCLK1/2/5 (19.2 MHz XO),
//                                      attempt safe chip ID reads for IMX890 / IMX615 / S5KJN1,
//                                      then reverse-power-down unconditionally (zero LDO guesses).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include "ZizhanCamCc.h"
#include "ZizhanCci.h"
#include "ZizhanCamIsp.h"
#include "../DitingAdreno/ArmSmmu4K/ArmSmmu4KProgram.h"
#include "DitingPlatformResources.h"
#include "QcomRpmh.h"

extern "C" {
bool diting_ufs_ready(void);
void pong_camera27_start(void);
unsigned pong_camera_usb_command(const char *line, char *out, unsigned room);
}

namespace {
constexpr uint64_t kTlmmBase = 0x0f100000ULL, kTlmmBytes = 0x00100000ULL;
constexpr uint64_t kGccCamBase = 0x00136000ULL, kGccCamBytes = 0x1000ULL;
constexpr uint64_t kCamccBase = 0x0ade0000ULL, kCamccBytes = 0x00020000ULL;
constexpr uint64_t kCci0Base = 0x0ac15000ULL, kCci1Base = 0x0ac16000ULL, kCciBytes = 0x1000ULL;
constexpr uint64_t kCmdDbBase = 0x80860000ULL, kCmdDbBytes = 0x20000ULL;

struct CamRail { const char *name; uint32_t mv; };
// Exact RPMh VRM regulator names & voltages from pong's fdt.dts (pm8010i / pm8010j).
constexpr CamRail kImx890Rails[] = {{"ldoj3", 1800}, {"ldoj5", 2800}, {"ldoi1", 1104}, {"ldoi5", 1784}};
constexpr CamRail kImx615Rails[] = {{"ldoj3", 1800}, {"ldoi3", 2904}, {"ldoj1", 1104}};
constexpr CamRail kS5kjn1Rails[] = {{"ldoj3", 1800}, {"ldoi6", 2800}, {"ldoi2", 1056}};

struct PinDesc { const char *name; uint32_t gpio; };
constexpr PinDesc kPins[] = {
    {"pm8008i_rst", 6},
    {"pm8008j_rst", 11},
    {"imx890_rst", 24},    // cam-sensor0 CAM_RESET1 (wide, cci0:m1, csiphy1)
    {"imx890_mclk", 101},  // cam-sensor0 CAMIF_MCLK1 (19.2 MHz)
    {"s5kjn1_mclk", 102},  // cam-sensor2 CAMIF_MCLK2 (uw, cci1:m0, csiphy2)
    {"imx615_mclk", 105},  // cam-sensor1 CAMIF_MCLK5 (front, cci0:m0, csiphy5)
    {"cci0_m0_sda", 110},  // cci0:m0 IMX615 (cci0_active, cci_i2c, pull-up)
    {"cci0_m0_scl", 111},
    {"cci0_m1_sda", 112},  // cci0:m1 IMX890 (cci1_active, cci_i2c, pull-up)
    {"cci0_m1_scl", 113},
    {"cci1_m0_sda", 114},  // cci1:m0 S5KJN1 (cci2_active, cci_i2c, pull-up)
    {"cci1_m0_scl", 115},
    {"s5kjn1_rst", 117},   // cam-sensor2 CAM_RESET2
    {"imx615_rst", 118},   // cam-sensor1 CAM_RESET5
};
constexpr unsigned kPinCount = sizeof(kPins) / sizeof(kPins[0]);

struct SensorProbe {
    const char *name;
    unsigned cci, master;
    uint32_t mclkRcg, mclkCbcr;
    uint32_t rstGpio, cciSda, cciScl;
    uint8_t addrs[4];
    uint16_t idReg;
    const CamRail *rails;
    unsigned railCount;
    int lastRc;
    uint16_t lastId;
    uint8_t lastAddr;
};
SensorProbe gSensors[] = {
    {"imx890_wide",  0, 1, 0x1501cu, 0x15034u, 24,  112, 113, {0x1a, 0x10, 0,    0},    0x0016, kImx890Rails, 4, -99, 0, 0},
    {"imx615_front", 0, 0, 0x1508cu, 0x150a4u, 118, 110, 111, {0x10, 0x1a, 0x54, 0},    0x0016, kImx615Rails, 3, -99, 0, 0},
    {"s5kjn1_uw",    1, 0, 0x15038u, 0x15050u, 117, 114, 115, {0x36, 0x10, 0x2d, 0x56}, 0x0000, kS5kjn1Rails, 3, -99, 0, 0},
};
constexpr unsigned kSensorCount = sizeof(gSensors) / sizeof(gSensors[0]);

unsigned gMode = 3;
bool gProbed = false, gCamccMapped = false, gTlmmMapped = false, gIdRan = false;
uint32_t gPinCfg[kPinCount], gPinIo[kPinCount];

volatile uint32_t *mapRange(uint64_t base, uint64_t bytes, IOMemoryMap **outMap) {
    IODeviceMemory *mem = IODeviceMemory::withRange(base, bytes);
    if (!mem) return nullptr;
    IOMemoryMap *m = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!m) return nullptr;
    *outMap = m;
    return reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
}

uint32_t mmioRd(void *ctx, uint32_t off) {
    __asm__ volatile("dmb oshld" ::: "memory");
    return static_cast<volatile uint32_t *>(ctx)[off / 4];
}
void mmioWr(void *ctx, uint32_t off, uint32_t v) {
    __asm__ volatile("dmb oshst" ::: "memory");
    static_cast<volatile uint32_t *>(ctx)[off / 4] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
void mmioPause(void *, unsigned us) { IODelay(us); }

void runReadOnlyProbe() {
    IOMemoryMap *tlmmMap = nullptr, *camccMap = nullptr;
    volatile uint32_t *tlmm = mapRange(kTlmmBase, kTlmmBytes, &tlmmMap);
    if (tlmm) {
        gTlmmMapped = true;
        for (unsigned i = 0; i < kPinCount; ++i) {
            const uint32_t off = kPins[i].gpio * 0x1000u;
            gPinCfg[i] = tlmm[off / 4];
            gPinIo[i] = tlmm[(off + 4) / 4];
        }
        tlmmMap->release();
    }
    volatile uint32_t *camcc = mapRange(kCamccBase, kCamccBytes, &camccMap);
    if (camcc) { gCamccMapped = true; camccMap->release(); }
    gProbed = true;
    IOLog("PongCamera: stage=1 mode=%u tlmm=%u camcc=%u pm8008i(g6)=%08x/%08x pm8008j(g11)=%08x/%08x imx890_rst(g24)=%08x/%08x mclk1(g101)=%08x/%08x cci0=%08x/%08x\n",
          gMode, unsigned(gTlmmMapped), unsigned(gCamccMapped),
          gPinCfg[0], gPinIo[0], gPinCfg[1], gPinIo[1],
          gPinCfg[2], gPinIo[2], gPinCfg[3], gPinIo[3],
          gPinCfg[6], gPinIo[6]);
}

static uint8_t *copyCmdDb() {
    IOMemoryMap *m = nullptr;
    volatile uint32_t *db = mapRange(kCmdDbBase, kCmdDbBytes, &m);
    if (!db) return nullptr;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    if (copy) {
        for (uint32_t i = 0; i < kCmdDbBytes; i += 4) {
            const uint32_t w = db[i / 4];
            memcpy(copy + i, &w, 4);
        }
    }
    m->release();
    return copy;
}

static unsigned railsEnable(const uint8_t *db, const CamRail *rails, unsigned count, uint32_t outAddr[5]) {
    unsigned done = 0;
    // Enable-only vote on pm8350c_bob (bobc1) if present in cmd-db (no voltage override).
    QcomRpmhResource bob = {};
    if (!qcom_cmd_db_find(db, kCmdDbBytes, "bobc1", &bob) && ((bob.address >> 16) & 7) == 4) {
        const uint32_t en = bob.address + 4u, one = 1u;
        if (diting_rpmh_vote_many(&en, &one, 1)) outAddr[done++] = bob.address;
    }
    for (unsigned i = 0; i < count && done < 5; ++i) {
        QcomRpmhResource res = {};
        if (qcom_cmd_db_find(db, kCmdDbBytes, rails[i].name, &res) || ((res.address >> 16) & 7) != 4) {
            IOLog("PongCamera: vrm %s missing/invalid (addr=0x%x)\n", rails[i].name, res.address);
            break;
        }
        const uint32_t addrs[2] = {res.address, res.address + 4u};
        const uint32_t vals[2] = {rails[i].mv, 1u};
        if (!diting_rpmh_vote_many(addrs, vals, 2)) {
            IOLog("PongCamera: vrm %s=%umV enable failed (addr=0x%x)\n", rails[i].name, rails[i].mv, res.address);
            break;
        }
        outAddr[done++] = res.address;
    }
    return done;
}

static void railsDisableReverse(const uint32_t addrs[5], unsigned done) {
    while (done-- > 0) {
        const uint32_t en = addrs[done] + 4u, off = 0u;
        (void)diting_rpmh_vote_many(&en, &off, 1);
    }
}

static bool tlmmIsApps(uint32_t cfg) {
    return !((cfg & (1u << 11)) && !(cfg & (1u << 12)));
}

static uint32_t tlmmSaveSet(volatile uint32_t *tlmm, uint32_t gpio, uint32_t val, uint32_t *oldCfg) {
    const uint32_t off = gpio * 0x1000u;
    const uint32_t cur = tlmm[off / 4];
    *oldCfg = cur;
    if (!tlmmIsApps(cur)) return cur;
    tlmm[off / 4] = (cur & ~0x3ffu) | (val & 0x3ffu);
    __asm__ volatile("dsb oshst" ::: "memory");
    return cur;
}

static void tlmmRestore(volatile uint32_t *tlmm, uint32_t gpio, uint32_t oldCfg) {
    if (!tlmmIsApps(oldCfg)) return;
    tlmm[(gpio * 0x1000u) / 4] = oldCfg;
    __asm__ volatile("dsb oshst" ::: "memory");
}

void logCmdDbVrm() {
    uint8_t *db = copyCmdDb();
    if (!db) { IOLog("PongCamera: cmd-db map failed\n"); return; }
    static const char *const kNames[] = {"ldoj3", "ldoj5", "ldoi1", "ldoi5", "ldoi3", "ldoj1", "ldoi6", "ldoi2"};
    for (const char *nm : kNames) {
        QcomRpmhResource res = {};
        const int rc = qcom_cmd_db_find(db, kCmdDbBytes, nm, &res);
        IOLog("PongCamera: cmd-db %s rc=%d addr=0x%x type=%u\n", nm, rc, res.address, (res.address >> 16) & 7u);
    }
    IOFreeData(db, kCmdDbBytes);
}

// Safely toggles clocks + CCI (and optionally exact fdt.dts RPMh VRM rails when powerRails==true)
// to attempt real chip ID reads; always unwinds every rail in strict reverse order.
void runChipIdProbe(bool powerRails) {
    gIdRan = true;
    uint8_t *db = powerRails ? copyCmdDb() : nullptr;
    if (powerRails && db) diting_rpmh_init();
    IOMemoryMap *gccMap = nullptr, *camccMap = nullptr, *cci0Map = nullptr, *cci1Map = nullptr, *tlmmMap = nullptr;
    volatile uint32_t *gccCam = mapRange(kGccCamBase, kGccCamBytes, &gccMap);
    volatile uint32_t *camcc = mapRange(kCamccBase, kCamccBytes, &camccMap);
    volatile uint32_t *cci0 = mapRange(kCci0Base, kCciBytes, &cci0Map);
    volatile uint32_t *cci1 = mapRange(kCci1Base, kCciBytes, &cci1Map);
    volatile uint32_t *tlmm = mapRange(kTlmmBase, kTlmmBytes, &tlmmMap);
    if (!gccCam || !camcc || !cci0 || !cci1 || !tlmm) {
        IOLog("PongCamera: id probe skipped (map failed gcc=%u camcc=%u cci0=%u cci1=%u tlmm=%u)\n",
              unsigned(!!gccCam), unsigned(!!camcc), unsigned(!!cci0), unsigned(!!cci1), unsigned(!!tlmm));
        if (db) IOFreeData(db, kCmdDbBytes);
        if (gccMap) gccMap->release();
        if (camccMap) camccMap->release();
        if (cci0Map) cci0Map->release();
        if (cci1Map) cci1Map->release();
        if (tlmmMap) tlmmMap->release();
        return;
    }
    // Enable GCC_CAMERA_{AHB,HF_AXI,SF_AXI,XO} at 0x00136000 (required by fdt.dts titan_top_gdsc & cam-cpas;
    // matches refs/zizhan ZizhanCamCapture.h:554-559 / ZizhanCamStream.h:776-784).
    const uint32_t gccOffs[4] = {0x004u, 0x010u, 0x018u, 0x020u};
    uint32_t gccSaved[4] = {};
    for (unsigned k = 0; k < 4; ++k) {
        gccSaved[k] = mmioRd(const_cast<uint32_t *>(gccCam), gccOffs[k]);
        mmioWr(const_cast<uint32_t *>(gccCam), gccOffs[k], gccSaved[k] | 1u);
    }
    IODelay(200);
    const uint32_t gccAhb = mmioRd(const_cast<uint32_t *>(gccCam), 0x004u);
    if (gccAhb & 0x80000000u) {
        IOLog("PongCamera: GCC_CAMERA_AHB halted (0x%08x hf=0x%08x sf=0x%08x xo=0x%08x)\n",
              gccAhb, gccCam[0x010u / 4], gccCam[0x018u / 4], gccCam[0x020u / 4]);
    }
    const ZizhanCamCcOps ccOps = {const_cast<uint32_t *>(camcc), mmioRd, mmioWr, mmioPause, 1000};
    for (unsigned i = 0; i < kSensorCount; ++i) {
        SensorProbe &s = gSensors[i];
        const uint32_t mclkGpio = (i == 0) ? 101u : (i == 1) ? 105u : 102u;
        const uint32_t rstOff = s.rstGpio * 0x1000u;
        const uint32_t oldRstCfg = tlmm[rstOff / 4], oldRstIo = tlmm[(rstOff + 4) / 4];
        uint32_t oldMclkCfg = 0, oldSdaCfg = 0, oldSclCfg = 0;
        // 1. Hold sensor in reset LOW before raising power rails.
        if (tlmmIsApps(oldRstCfg)) {
            tlmm[(rstOff + 4) / 4] = oldRstIo & ~2u;
            tlmm[rstOff / 4] = (oldRstCfg & ~0x3ffu) | 0x200u;
            __asm__ volatile("dsb oshst" ::: "memory");
        }
        IOSleep(5);
        uint32_t railAddrs[5] = {};
        unsigned railsOn = 0;
        if (powerRails && db) {
            railsOn = railsEnable(db, s.rails, s.railCount, railAddrs);
            if (railsOn < s.railCount) {
                railsDisableReverse(railAddrs, railsOn);
                tlmm[(rstOff + 4) / 4] = oldRstIo;
                tlmm[rstOff / 4] = oldRstCfg;
                s.lastRc = -5;
                IOLog("PongCamera: id %s skipped (only %u/%u VRM rails enabled)\n", s.name, railsOn, s.railCount);
                continue;
            }
            IOSleep(5);
        }
        const uint32_t cciRcg = s.cci ? 0x13148u : 0x1312cu;
        const uint32_t cciCbcr = s.cci ? 0x13160u : 0x13144u;
        volatile uint32_t *cciRegs = s.cci ? cci1 : cci0;
        const ZizhanCciOps cciOps = {const_cast<uint32_t *>(cciRegs), mmioRd, mmioWr, mmioPause, 2000};
        unsigned stage = 0;
        // 2. Enable 19.2 MHz MCLK clock + mux cam_mclk (func=1, 6 mA, bias-disable -> 0x84).
        int rc = zizhan_camcc_mclk_on(&ccOps, s.mclkRcg, s.mclkCbcr, &stage);
        if (!rc) {
            (void)tlmmSaveSet(tlmm, mclkGpio, 0x84u, &oldMclkCfg);
            IOSleep(1);
            // 3. Release reset HIGH, wait 10 ms for sensor PLL/I2C boot.
            if (tlmmIsApps(oldRstCfg)) {
                tlmm[(rstOff + 4) / 4] = oldRstIo | 2u;
                __asm__ volatile("dsb oshst" ::: "memory");
            }
            IOSleep(10);
            // 4. Enable CCI clock + mux sensor's exact SDA/SCL pair (func=1, 2 mA, pull-up -> 0x07).
            rc = zizhan_cci_clocks_on_for(&ccOps, cciRcg, cciCbcr);
            if (!rc) {
                (void)tlmmSaveSet(tlmm, s.cciSda, 0x07u, &oldSdaCfg);
                (void)tlmmSaveSet(tlmm, s.cciScl, 0x07u, &oldSclCfg);
                uint32_t lastIrq = 0;
                uint8_t hitAddr = 0;
                const char *failStep = "none";
                rc = -1;
                for (unsigned a = 0; a < 4 && s.addrs[a]; ++a) {
                    int trc = zizhan_cci_reset_init_m(&cciOps, s.master);
                    if (!trc) {
                        uint8_t buf[2] = {0, 0};
                        trc = zizhan_cci_read16_m(&cciOps, s.master, s.addrs[a], s.idReg, buf, 2);
                        if (!trc) {
                            s.lastId = uint16_t((buf[0] << 8) | buf[1]);
                            hitAddr = s.addrs[a];
                            rc = 0;
                            break;
                        }
                        failStep = "read";
                        lastIrq = cciRegs[0xc0c / 4];
                    } else {
                        failStep = "reset";
                        lastIrq = cciRegs[0xc0c / 4];
                    }
                    rc = trc;
                }
                s.lastAddr = hitAddr ? hitAddr : s.addrs[0];
                if (rc) IOLog("PongCamera: id %s failed(%s) cci%u:m%u pads=%u/%u rc=%d hw=0x%x irq0=0x%x irqm=0x%x cbcr=0x%x gdsc=0x%x\n",
                              s.name, failStep, s.cci, s.master, s.cciSda, s.cciScl, rc,
                              cciRegs[0], lastIrq, cciRegs[0xc04 / 4],
                              camcc[cciCbcr / 4], camcc[ZizhanCamCcTitanGdscr / 4]);
                tlmmRestore(tlmm, s.cciScl, oldSclCfg);
                tlmmRestore(tlmm, s.cciSda, oldSdaCfg);
                // Disable CCI branches + core AHB BEFORE mclk_off (never collapse titan_top_gdsc with MCLK on;
                // matches ZizhanCamProbe.h:208-211).
                const uint32_t offBr[3] = {cciCbcr, 0x131acu, 0x13164u};
                for (unsigned b = 0; b < 3; ++b) {
                    mmioWr(const_cast<uint32_t *>(camcc), offBr[b], camcc[offBr[b] / 4] & ~1u);
                }
                mmioWr(const_cast<uint32_t *>(camcc), 0x131f0u, camcc[0x131f0u / 4] & ~1u);
            } else {
                IOLog("PongCamera: id %s cci_clocks_on failed rc=%d gcc004=0x%x gdsc=0x%x cfg=0x%x cciCbcr=0x%x ahb=0x%x\n",
                      s.name, rc, gccCam[0x004u / 4], camcc[ZizhanCamCcTitanGdscr / 4],
                      camcc[(ZizhanCamCcTitanGdscr + 4u) / 4], camcc[cciCbcr / 4], camcc[0x131f0u / 4]);
            }
            if (tlmmIsApps(oldRstCfg)) {
                tlmm[(rstOff + 4) / 4] = oldRstIo & ~2u;
                __asm__ volatile("dsb oshst" ::: "memory");
            }
            tlmmRestore(tlmm, mclkGpio, oldMclkCfg);
        } else {
            IOLog("PongCamera: id %s mclk_on failed stage=%u rc=%d gcc004=0x%x gdsc=0x%x cfg=0x%x rcg=0x%x cbcr=0x%x\n",
                  s.name, stage, rc, gccCam[0x004u / 4], camcc[ZizhanCamCcTitanGdscr / 4],
                  camcc[(ZizhanCamCcTitanGdscr + 4u) / 4], camcc[s.mclkRcg / 4], camcc[s.mclkCbcr / 4]);
        }
        (void)zizhan_camcc_mclk_off(&ccOps, s.mclkCbcr);
        if (railsOn) railsDisableReverse(railAddrs, railsOn);
        tlmm[(rstOff + 4) / 4] = oldRstIo;
        tlmm[rstOff / 4] = oldRstCfg;
        __asm__ volatile("dsb oshst" ::: "memory");
        s.lastRc = rc;
        IOLog("PongCamera: id %s powered=%u cci%u:m%u pads=%u/%u addr=0x%02x reg=0x%04x rc=%d id=0x%04x\n",
              s.name, unsigned(railsOn >= s.railCount), s.cci, s.master, s.cciSda, s.cciScl, s.lastAddr, s.idReg, rc, s.lastId);
    }
    for (int k = 3; k >= 0; --k) {
        mmioWr(const_cast<uint32_t *>(gccCam), gccOffs[k], gccSaved[k]);
    }
    if (db) IOFreeData(db, kCmdDbBytes);
    gccMap->release(); camccMap->release(); cci0Map->release(); cci1Map->release(); tlmmMap->release();
}

// Camera M2: SM8475 Titan 680 v1.1 TPG1 -> CSID-lite0 -> VFE-lite0 -> 0x9f500000 SMMU DMA self-test.
// Proves APPS SMMU IFE SID mapping + CAM_CC PLL0/ISP clocks + RDI0 DMA write real frames to DRAM.
static char gTpgSummary[220] = "not run (use 'camera tpg')";

struct PongCamSmmuCtx {
    IOMemoryMap *smmuMap = nullptr;
    volatile uint8_t *va = nullptr;
    size_t len = 0;
    IOBufferMemoryDescriptor *tables = nullptr;
    uint64_t table_pa = 0;
    unsigned bank = 0, slot = 0, pages = 0;
    uint32_t old_smr = 0, old_s2cr = 0;
    ArmSmmu4KConfig lower{};
    ArmSmmu4KResult built{};
    ArmSmmu4KContextConfig cc{};
    ArmSmmu4KRange range{};
    bool installed = false;
    static constexpr uint64_t kCarveoutPa = 0x9f500000ull, kCarveoutBytes = 0x00800000ull;
    static constexpr uint16_t kIfeSidBase = 0x0800u, kIfeSidMask = 0x0460u, kAsid = 0x0800u;

    uint32_t r32(size_t off) const { uint32_t v = *reinterpret_cast<const volatile uint32_t *>(va + off); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
    void w32(size_t off, uint32_t v) { __asm__ volatile("dmb oshst" ::: "memory"); *reinterpret_cast<volatile uint32_t *>(va + off) = v; __asm__ volatile("dsb sy" ::: "memory"); }
    static int ioRd32(void *p, size_t o, uint32_t *out) { auto *s = static_cast<PongCamSmmuCtx *>(p); if (!out || (o & 3) || o + 4 > s->len) return 1; *out = s->r32(o); return 0; }
    static int ioRd64(void *p, size_t o, uint64_t *out) { auto *s = static_cast<PongCamSmmuCtx *>(p); if (!out || (o & 7) || o + 8 > s->len) return 1; *out = *reinterpret_cast<const volatile uint64_t *>(s->va + o); __asm__ volatile("dmb oshld" ::: "memory"); return 0; }
    static int ioWr32(void *p, size_t o, uint32_t v) { auto *s = static_cast<PongCamSmmuCtx *>(p); if ((o & 3) || o + 4 > s->len) return 1; s->w32(o, v); return 0; }
    static int ioWr64(void *p, size_t o, uint64_t v) { auto *s = static_cast<PongCamSmmuCtx *>(p); if ((o & 7) || o + 8 > s->len) return 1; __asm__ volatile("dmb oshst" ::: "memory"); *reinterpret_cast<volatile uint64_t *>(s->va + o) = v; __asm__ volatile("dsb sy" ::: "memory"); return 0; }
    static int ioBar(void *) { __asm__ volatile("dsb sy" ::: "memory"); return 0; }

    bool setup() {
        if (!diting_ufs_ready()) return false;
        volatile uint32_t *p = mapRange(0x15000000ull, 0x100000u, &smmuMap);
        if (!p) return false;
        va = reinterpret_cast<volatile uint8_t *>(p); len = 0x100000u;
        tables = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone), 65536, 4096);
        if (!tables) { teardown(); return false; }
        IOByteCount span = 0;
        table_pa = tables->getPhysicalSegment(0, &span, kIOMemoryMapperNone);
        if (!table_pa || (table_pa & 4095) || span < 65536) { teardown(); return false; }
        bzero(tables->getBytesNoCopy(), 65536);
        if (!diting_smmu_lease_lock()) { teardown(); return false; }
        bool ok = false;
        do {
            const uint32_t id0 = r32(0x20), id1 = r32(0x24), id2 = r32(0x28);
            const bool exids = (id0 >> 8) & 1;
            const uint32_t validSmr = exids ? 0u : (1u << 31), validS2cr = exids ? (1u << 10) : 0u;
            const uint32_t sidMask = exids ? 0xffffu : ((1u << ((id0 >> 9) & 15)) - 1u);
            unsigned groups = id0 & 255u, banks = id1 & 255u;
            if (groups > 120) groups = 120;
            if (banks > 78) banks = 78;
            pages = 1u << (((id1 >> 28) & 7) + 1);
            if (!groups || banks < 4 || (pages + banks) * 4096 > len) break;
            unsigned free_slot = 0xffffffffu; bool conflict = false; bool used[128] = {};
            for (unsigned i = 0; i < groups; ++i) {
                const uint32_t smr = r32(0x800 + 4 * i), s2cr = r32(0xc00 + 4 * i);
                const bool active = exids ? ((s2cr & validS2cr) != 0) : ((smr & validSmr) != 0);
                if (!active) { free_slot = i; continue; }
                if (((s2cr >> 16) & 3u) == 0u && (s2cr & 255u) < 128u) used[s2cr & 255u] = true;
                const uint32_t m = (smr >> 16) & (exids ? 0xffffu : 0x7fffu);
                if (((smr ^ kIfeSidBase) & sidMask & ~(m | kIfeSidMask)) == 0u) conflict = true;
            }
            if (conflict || free_slot == 0xffffffffu) break;
            unsigned cb_pick = 0xffffffffu;
            for (unsigned off = 0; off < banks - 1 && off < 32; ++off) {
                const unsigned b = banks - 1 - off;
                if (b < 128u && !used[b] && !(r32((pages + b) * 4096) & 1u)) { cb_pick = b; break; }
            }
            if (cb_pick == 0xffffffffu) break;
            slot = free_slot; bank = cb_pick;
            old_smr = r32(0x800 + 4 * slot); old_s2cr = r32(0xc00 + 4 * slot);
            lower = {32, 36, table_pa, size_t((kCarveoutBytes / 4096ull) + 16ull)};
            range = {kCarveoutPa, kCarveoutPa, kCarveoutBytes, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2};
            if (ArmSmmu4KBuild(&lower, &range, 1, static_cast<uint64_t *>(tables->getBytesNoCopy()), 16, &built) != ArmSmmu4KSuccess) break;
            for (uintptr_t a = reinterpret_cast<uintptr_t>(tables->getBytesNoCopy()) & ~uintptr_t(63),
                           e = reinterpret_cast<uintptr_t>(tables->getBytesNoCopy()) + built.table_pages * 4096; a < e; a += 64)
                __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
            __asm__ volatile("dsb sy" ::: "memory");
            cc = {}; cc.lower = &lower; cc.lower_tables = &built; cc.id0 = id0; cc.id2 = id2;
            cc.asid = kAsid; cc.coherent_walk = 1; cc.polled_faults = 1; cc.ignore_top_byte = 1; cc.shared_asid = 1;
            ArmSmmu4KIo io = {this, len, ioRd32, ioRd64, ioWr32, ioWr64, ioBar, 1};
            ArmSmmu4KProgramResult prog{};
            if (ArmSmmu4KProgramDisabledContext(&io, bank, &cc, 4096, &prog) != ArmSmmu4KSuccess) break;
            const uint32_t want_smr = validSmr | (uint32_t(kIfeSidMask) << 16) | kIfeSidBase;
            const uint32_t want_s2cr = bank | validS2cr;
            w32(0xc00 + 4 * slot, bank); w32(0x800 + 4 * slot, want_smr);
            if (exids) w32(0xc00 + 4 * slot, want_s2cr);
            installed = (r32(0x800 + 4 * slot) == want_smr && r32(0xc00 + 4 * slot) == want_s2cr);
            ok = installed;
        } while (false);
        diting_smmu_lease_unlock();
        if (!ok) teardown();
        return ok;
    }
    uint32_t readFsr() {
        if (!installed) return 0;
        const size_t cb = (pages + bank) * 4096;
        const uint32_t fsr = r32(cb + 0x58);
        if (fsr) w32(cb + 0x58, fsr);
        return fsr;
    }
    void teardown() {
        if (installed && va && diting_smmu_lease_lock()) {
            w32(0xc00 + 4 * slot, 0x20000u);
            ArmSmmu4KIo io = {this, len, ioRd32, ioRd64, ioWr32, ioWr64, ioBar, 1};
            ArmSmmu4KProgramResult dis{};
            (void)ArmSmmu4KDisableOwnedContext(&io, bank, &cc, 2048, &dis);
            w32(0x800 + 4 * slot, old_smr); w32(0xc00 + 4 * slot, old_s2cr);
            installed = false;
            diting_smmu_lease_unlock();
        }
        if (tables) { tables->release(); tables = nullptr; }
        if (smmuMap) { smmuMap->release(); smmuMap = nullptr; va = nullptr; }
    }
    ~PongCamSmmuCtx() { teardown(); }
};

void runTpgCapture() {
    IOMemoryMap *gccMap = nullptr, *camccMap = nullptr, *tpgMap = nullptr, *csidMap = nullptr, *vfeMap = nullptr, *carveMap = nullptr;
    volatile uint32_t *gccCam = mapRange(kGccCamBase, kGccCamBytes, &gccMap);
    volatile uint32_t *camcc = mapRange(kCamccBase, kCamccBytes, &camccMap);
    volatile uint32_t *tpg1 = mapRange(0x0acf7000ull, 0x1000u, &tpgMap);
    volatile uint32_t *csid = mapRange(0x0acc6000ull, 0x1000u, &csidMap);
    volatile uint32_t *vfe = mapRange(0x0acc7000ull, 0x1800u, &vfeMap);
    IODeviceMemory *cmem = IODeviceMemory::withRange(PongCamSmmuCtx::kCarveoutPa, PongCamSmmuCtx::kCarveoutBytes);
    carveMap = cmem ? cmem->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (cmem) cmem->release();
    if (!gccCam || !camcc || !tpg1 || !csid || !vfe || !carveMap) {
        snprintf(gTpgSummary, sizeof gTpgSummary, "FAIL mmio-map");
        if (carveMap) carveMap->release(); if (vfeMap) vfeMap->release(); if (csidMap) csidMap->release();
        if (tpgMap) tpgMap->release(); if (camccMap) camccMap->release(); if (gccMap) gccMap->release();
        return;
    }
    const uint32_t gccOffs[4] = {0x004, 0x010, 0x018, 0x020};
    uint32_t gccSaved[4] = {};
    for (unsigned k = 0; k < 4; ++k) { gccSaved[k] = mmioRd(const_cast<uint32_t *>(gccCam), gccOffs[k]); mmioWr(const_cast<uint32_t *>(gccCam), gccOffs[k], gccSaved[k] | 1u); }
    IODelay(200);
    PongCamSmmuCtx smmu;
    ZizhanCamCcOps ccOps = {const_cast<uint32_t *>(camcc), mmioRd, mmioWr, mmioPause, 2000};
    ZizhanCamCcOps tpgOps = {const_cast<uint32_t *>(tpg1), mmioRd, mmioWr, mmioPause, 2000};
    ZizhanCamCcOps csidOps = {const_cast<uint32_t *>(csid), mmioRd, mmioWr, mmioPause, 2000};
    ZizhanCamCcOps vfeOps = {const_cast<uint32_t *>(vfe), mmioRd, mmioWr, mmioPause, 2000};
    unsigned clkStage = 0;
    bool clksOn = false;
    if (!smmu.setup()) {
        snprintf(gTpgSummary, sizeof gTpgSummary, "FAIL smmu-setup");
    } else if (zizhan_camcc_isp_clocks_on(&ccOps, &clkStage) != ZizhanCamCcOk) {
        snprintf(gTpgSummary, sizeof gTpgSummary, "FAIL isp-clocks stage=%u", clkStage);
    } else {
        clksOn = true;
        volatile uint8_t *dst = reinterpret_cast<volatile uint8_t *>(carveMap->getVirtualAddress());
        volatile uint64_t *dst64 = reinterpret_cast<volatile uint64_t *>(dst);
        for (size_t i = 0; i < ZIZHAN_CAM_OV13B10_BYTES / 8u; ++i) dst64[i] = 0ull;
        __asm__ volatile("dsb sy" ::: "memory");
        const int rstRc = zizhan_csid_lite_reset(&csidOps);
        zizhan_vfe_lite_wm0_start(&vfeOps, uint32_t(PongCamSmmuCtx::kCarveoutPa), ZIZHAN_CAM_OV13B10_H, ZIZHAN_CAM_OV13B10_STRIDE, 0);
        zizhan_csid_lite_start_rdi0(&csidOps, 1u, 4u, 0x3210u, 1);
        (void)zizhan_tpg_start(&tpgOps, ZIZHAN_CAM_OV13B10_W, ZIZHAN_CAM_OV13B10_H, 4u);
        uint32_t bdone = 0, rdiIrq = 0;
        for (unsigned ms = 0; ms < 60; ++ms) {
            IOSleep(1);
            bdone |= mmioRd(const_cast<uint32_t *>(csid), 0x8c);
            rdiIrq |= mmioRd(const_cast<uint32_t *>(csid), 0xec);
            if (bdone & 0x6u) break;
        }
        zizhan_tpg_stop(&tpgOps);
        zizhan_csid_lite_stop_rdi0(&csidOps);
        zizhan_vfe_lite_wm0_stop(&vfeOps);
        const uint32_t fsr = smmu.readFsr();
        ZizhanRaw10Stats st{};
        zizhan_raw10_analyze(const_cast<const uint8_t *>(dst), ZIZHAN_CAM_OV13B10_W, ZIZHAN_CAM_OV13B10_H, ZIZHAN_CAM_OV13B10_STRIDE, &st);
        snprintf(gTpgSummary, sizeof gTpgSummary, "rst=%d bdone=0x%x rdi=0x%x fsr=0x%x nz=%u/%u min=%u max=%u mean=%u fnv=0x%x",
                 rstRc, bdone, rdiIrq, fsr, st.nonzero_pixels, st.total_pixels, st.min10, st.max10, st.mean10, st.fnv1a32);
        IOLog("PongCamera: M2 TPG %s\n", gTpgSummary);
    }
    if (clksOn) zizhan_camcc_isp_clocks_off(&ccOps);
    smmu.teardown();
    for (int k = 3; k >= 0; --k) mmioWr(const_cast<uint32_t *>(gccCam), gccOffs[k], gccSaved[k]);
    carveMap->release(); vfeMap->release(); csidMap->release(); tpgMap->release(); camccMap->release(); gccMap->release();
}

void deferredIdProbe(void *, wait_result_t) {
    // Wait for DitingAdreno / RPMh mmcx bring-up to finish (matches ZizhanCamProbe.h:225).
    IOSleep(40000);
    runChipIdProbe(gMode >= 3);
}
}  // namespace

extern "C" void pong_camera27_start(void) {
    unsigned parsed = gMode;
    if (PE_parse_boot_argn("pong_cam", &parsed, sizeof parsed)) gMode = parsed;
    if (!gMode || gProbed) return;
    runReadOnlyProbe();
    if (gMode >= 2) {
        logCmdDbVrm();
        thread_t th = nullptr;
        if (kernel_thread_start(deferredIdProbe, nullptr, &th) == KERN_SUCCESS && th) {
            thread_deallocate(th);
        }
    }
}

extern "C" unsigned pong_camera_usb_command(const char *line, char *out, unsigned room) {
    if (!room) return 0;
    if (!gProbed && gMode) runReadOnlyProbe();
    if (line && (!strcmp(line, "camera id") || !strcmp(line, "cam id"))) runChipIdProbe(true);
    if (line && (!strcmp(line, "camera id nopwr") || !strcmp(line, "cam id nopwr"))) runChipIdProbe(false);
    if (line && (!strcmp(line, "camera tpg") || !strcmp(line, "cam tpg"))) runTpgCapture();
    int n = snprintf(out, room,
                     "camera m2 mode=%u tlmm=%u camcc=%u id_ran=%u (IMX890 cci0:m1 csiphy1, IMX615 cci0:m0 csiphy5, S5KJN1 cci1:m0 csiphy2)\n  tpg: %s\n",
                     gMode, unsigned(gTlmmMapped), unsigned(gCamccMapped), unsigned(gIdRan), gTpgSummary);
    for (unsigned i = 0; i < kSensorCount && n >= 0 && unsigned(n) < room; ++i) {
        const SensorProbe &s = gSensors[i];
        n += snprintf(out + n, room - n, "  sensor %-12s cci%u:m%u pads=%u/%u addr=0x%02x reg=0x%04x rc=%d id=0x%04x\n",
                      s.name, s.cci, s.master, s.cciSda, s.cciScl, s.lastAddr ? s.lastAddr : s.addrs[0], s.idReg, s.lastRc, s.lastId);
    }
    for (unsigned i = 0; i < kPinCount && n >= 0 && unsigned(n) < room; ++i) {
        n += snprintf(out + n, room - n, "  %-12s g%-3u cfg=%08x io=%08x\n",
                      kPins[i].name, kPins[i].gpio, gPinCfg[i], gPinIo[i]);
    }
    return n < 0 ? 0 : unsigned(n) < room ? unsigned(n) : room - 1;
}
