// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong's motion, light and proximity sensors, through Qualcomm's sensor hub on the SLPI. Boot-arg pong_sensors (absent or 0: off):
//   1 read the SLPI's shared-memory state only   2 boot it, serve its files, stream and log   3 and publish to iOS as HID devices
// RAM only: the DSP image and its files come from the RAM firmware pack, and the hub cannot write anything.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include "PongSlpi.h"
#include "PongFastRpc.h"
#include "PongSensorHid.h"
#include "PongSensorService27.h"
#include "PongSmmu.h"
#include "../DitingPower/PongFwPack.h"

#undef native_adsp_stats
extern "C" {
kern_return_t thread_terminate(thread_t);
extern volatile int32_t native_adsp_stats[16];  // the audio DSP's; the SLPI's are pong_slpi_stats
extern volatile uint64_t native_hid_input_object;
IOService *pong_motion_hid_start(unsigned sensor, IOService *provider);
int pong_motion_hid_submit(IOService *device, uint8_t *report, uint32_t length);
extern "C" bool pong_voice_earpiece_active(void) __attribute__((weak_import));
extern "C" void pong_backlight_prox_blank(bool blank) __attribute__((weak_import));
extern "C" void pong_touch_prox_suppress(bool suppress) __attribute__((weak_import));
void pong_sensors27_start(void);
unsigned pong_sensors_usb_command(const char *line, char *out, unsigned room);
}

namespace {
constexpr uint32_t kStream = 0x541, kPoolBytes = 4 << 20;  // compute-cb@1, the hub's own protection domain
constexpr uint64_t kPoolIova = 0xa0000000;
constexpr uint32_t kPdmPort = 0x4005;  // SERVREG locator (QMI 0x40 inst 0x101) for SLPI

unsigned mode = 3;  // default on (0 boot-arg chars); override with pong_sensors=0..3
unsigned orientHid = 1;  // override with pong_orient_hid=0|1 or "sensors orient 0|1"
unsigned kernelHid = 0;  // 0: backboardd userland virtual HID (all 6 sensors + call prox); 2: kernel IOHIDEventService
uint32_t magAxisMask = 0;  // override with sns-mag-axis=<mask> (bit0 flipX, bit1 flipY, bit2 flipZ, bit3 swapXY)
IOLock *lock;                       // ssc, ring, latest, rpc, gSnap
struct PongSensorSnapshot {
    uint32_t version, seq;
    uint32_t orient;       // UIDeviceOrientation 0..6
    int32_t lux_milli;     // millilux, -1 unknown
    uint32_t prox;         // 0 far, 1 near
    uint32_t accel_n, gyro_n, mag_n;
    int32_t accel_mg[3];   // Apple frame (g * 1000, flat face up z ~ -1000)
    int32_t gyro_mrad[3];  // right-hand mrad/s
    int32_t mag_mut[3];    // milli-uT
};
static_assert(sizeof(PongSensorSnapshot) == 68, "PongSensorSnapshot must be 68 bytes");
static PongSensorSnapshot gSnap;
static struct sysctl_oid gSensorsOid;
static int sensorsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request) {
    if (request->newptr) return EPERM;  // read-only snapshot
    PongSensorSnapshot out = {};
    if (lock) {
        IOLockLock(lock);
        out = gSnap;
        IOLockUnlock(lock);
    }
    out.version = __atomic_load_n(&kernelHid, __ATOMIC_RELAXED) == 2 ? 2u : 1u;
    return SYSCTL_OUT(request, &out, sizeof out);
}
static void sensorsPublishSysctl() {
    static bool published;
    if (published) return;
    published = true;
    gSensorsOid.oid_parent = &sysctl__kern_children;
    gSensorsOid.oid_number = OID_AUTO;
    gSensorsOid.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gSensorsOid.oid_name = "pong_sensors";
    gSensorsOid.oid_handler = sensorsSysctl;
    gSensorsOid.oid_fmt = "S";
    gSensorsOid.oid_descr = "Read-only SLPI sensor snapshot for backboardd virtual HID";
    gSensorsOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gSensorsOid);
}
PongSsc ssc;
PongSlpiChannel *qrtr, *rpcChannel;
uint32_t pdmNode, pdmAnnounced, pdmRequests;
int32_t latestLuxMilli = -1;
int32_t lastFileStep, lastFileVal;
volatile uint8_t *filesBank;
struct Sample {uint32_t sensor, value[3];};
Sample ring[64];
uint32_t ringIn, ringOut, dropped;
struct {uint32_t value[3], count;} latest[PongSensorCount];
uint32_t hidSent[PongSensorCount + 1], hidErr[PongSensorCount + 1];
int32_t hidLastErr[PongSensorCount + 1];
unsigned orientation;               // UIDeviceOrientation, 0: not known yet
struct {bool up, answered; uint64_t context; int32_t value;} rpc;
PongFrpc *files;

uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

// ---- callbacks on the DSP link's thread: they copy and wake, never wait on the DSP ----
int sscSend(void *, const uint8_t *data, uint32_t length) {return pong_slpi_send(qrtr, data, length);}
void sscSample(void *, unsigned sensor, const uint32_t value[3]) {
    memcpy(latest[sensor].value, value, 12);
    latest[sensor].count++;
    gSnap.seq++;
    if (sensor == PongAccel) {
        gSnap.accel_n++;
        for (unsigned i = 0; i < 3; ++i) {
            // m/s^2 -> negated Apple g * 1000 (flat face up z ~ -1000 mg)
            const int64_t ms2 = pong_float_fixed(value[i], 10) * 1000 / 1024;
            gSnap.accel_mg[i] = int32_t(-(ms2 * 100000) / 980665);
        }
    } else if (sensor == PongGyro) {
        gSnap.gyro_n++;
        for (unsigned i = 0; i < 3; ++i) gSnap.gyro_mrad[i] = int32_t(pong_float_fixed(value[i], 10) * 1000 / 1024);
    } else if (sensor == PongMag) {
        gSnap.mag_n++;
        for (unsigned i = 0; i < 3; ++i) {
            int64_t val = pong_float_fixed(value[i], 10) * 1000 / 1024;
            if (ssc.cal_valid[PongCalMag]) {
                val -= pong_float_fixed(ssc.cal_bias_bits[PongCalMag][i], 10) * 1000 / 1024;
            }
            gSnap.mag_mut[i] = int32_t(val);
        }
    } else if (sensor == PongProximity) {
        const uint32_t near = value[0] ? 1u : 0u;
        const uint32_t prev = gSnap.prox;
        gSnap.prox = near;
        if (near != prev && &pong_voice_earpiece_active && pong_voice_earpiece_active()) {
            if (&pong_backlight_prox_blank) pong_backlight_prox_blank(near != 0);
            if (&pong_touch_prox_suppress) pong_touch_prox_suppress(near != 0);
            IOLog("PongSensors: call ear proximity %s -> display/touch %s\n", near ? "NEAR" : "FAR", near ? "OFF" : "ON");
        }
    }
    if (sensor == PongLight) {
        const int64_t lux = pong_float_fixed(value[0], 10) * 1000 / 1024;
        gSnap.lux_milli = int32_t(lux);
        const long long ml = pong_float_fixed(value[0], 10) * 1000 / 1024;
        __atomic_store_n(&latestLuxMilli, ml < 0 ? 0 : (ml > 200000000 ? 200000000 : int32_t(ml)), __ATOMIC_RELEASE);
    }
    if (ringIn - ringOut == 64) {dropped++; return;}
    Sample &s = ring[ringIn++ % 64];
    s.sensor = sensor; memcpy(s.value, value, 12);
    IOLockWakeup(lock, &ringIn, true);
}
// SLPI pd-mapper / SERVREG locator (QMI 0x40 inst 0x101), modeled on refs/zizhan/drivers/PongPower/ZizhanSlpi.cpp:196-249.
// Caller holds `lock`.
void pdmAnnounce(uint32_t node) {
    if (node == pdmNode) return;
    uint32_t c[5] = {PongQrtrNewServer, 0x40, 0x101, PONG_QRTR_NODE, kPdmPort};
    if (!pong_qrtr_send(&ssc, PongQrtrNewServer, PONG_QRTR_CONTROL, node, PONG_QRTR_CONTROL,
                        reinterpret_cast<const uint8_t *>(c), sizeof c)) {
        pdmNode = node;
        pdmAnnounced++;
        IOLog("PongSensors: pd-mapper announced service=0x40 instance=0x101 port=0x%x node=%u\n", kPdmPort, node);
    }
}
void pdmHandle(const PongQrtrPacket &p) {
    if (p.confirm) {
        uint8_t resume[20] = {0};
        pong_put32(resume, PongQrtrResumeTx);
        pong_put32(resume + 4, PONG_QRTR_NODE);
        pong_put32(resume + 8, kPdmPort);
        (void)pong_qrtr_send(&ssc, PongQrtrResumeTx, kPdmPort, p.node, p.port, resume, sizeof resume);
    }
    const uint8_t *q = p.data;
    const uint32_t n = p.size;
    if (n < 7) return;
    const uint8_t type = q[0];
    const uint16_t txn = uint16_t(q[1] | (q[2] << 8)), msg = uint16_t(q[3] | (q[4] << 8)), len = uint16_t(q[5] | (q[6] << 8));
    if (type != 0 || 7u + len > n) return;
    char name[80] = "";
    for (uint32_t at = 7; at + 3 <= 7u + len;) {
        const uint8_t t = q[at];
        const uint16_t l = uint16_t(q[at + 1] | (q[at + 2] << 8));
        if (at + 3 + l > 7u + len) break;
        if (t == 0x01) {
            const uint32_t k = l < sizeof name - 1 ? l : sizeof name - 1;
            memcpy(name, q + at + 3, k);
            name[k] = 0;
        }
        at += 3 + l;
    }
    pdmRequests++;
    uint8_t r[160];
    uint32_t o = 7;
    auto tlv = [&](uint8_t t, const uint8_t *v, uint16_t l) {
        if (o + 3u + l > sizeof r) return;
        r[o] = t; r[o + 1] = uint8_t(l); r[o + 2] = uint8_t(l >> 8);
        memcpy(r + o + 3, v, l); o += 3u + l;
    };
    const uint8_t ok[4] = {0, 0, 0, 0};
    tlv(0x02, ok, 4);
    const bool ours = msg == 0x21 && !strcmp(name, "tms/servreg");
    const uint16_t total = ours ? 2 : 0, rev = 1;
    if (msg == 0x21) {
        tlv(0x10, reinterpret_cast<const uint8_t *>(&total), 2);
        tlv(0x11, reinterpret_cast<const uint8_t *>(&rev), 2);
        uint8_t list[128];
        uint32_t L = 0;
        list[L++] = uint8_t(total);
        static const char *const doms[2] = {"msm/slpi/root_pd", "msm/slpi/sensor_pd"};
        for (unsigned k = 0; ours && k < 2; ++k) {
            const uint32_t dl = uint32_t(strlen(doms[k])), inst = 90, data = 0;
            list[L++] = uint8_t(dl);
            memcpy(list + L, doms[k], dl); L += dl;
            memcpy(list + L, &inst, 4); L += 4;
            list[L++] = 0;  // service_data_valid
            memcpy(list + L, &data, 4); L += 4;
        }
        tlv(0x12, list, uint16_t(L));
    }
    r[0] = 2; r[1] = uint8_t(txn); r[2] = uint8_t(txn >> 8); r[3] = uint8_t(msg); r[4] = uint8_t(msg >> 8);
    r[5] = uint8_t(o - 7); r[6] = uint8_t((o - 7) >> 8);
    (void)pong_qrtr_send(&ssc, PongQrtrData, kPdmPort, p.node, p.port, r, o);
    IOLog("PongSensors: pd-mapper req msg=0x%x txn=%u name='%s' from %u:%x -> %u domain(s)\n",
          msg, txn, name, p.node, p.port, total);
}
void qrtrState(void *, int up) {
    IOLog("PongSensors: router channel %s\n", up ? "up" : "down");
    if (!up) {IOLockLock(lock); pdmNode = 0; pong_ssc_down(&ssc); IOLockUnlock(lock);}
}
void qrtrReceive(void *, const uint8_t *data, uint32_t length) {
    PongQrtrPacket p;
    IOLockLock(lock);
    if (pong_qrtr_parse(data, length, &p) && p.type == PongQrtrData && p.to == kPdmPort) {
        pdmHandle(p);
    } else {
        pong_ssc_input(&ssc, data, length);
        if (pong_qrtr_parse(data, length, &p)) {
            if (p.type == PongQrtrHello) pdmAnnounce(p.node);
            else if (p.type == PongQrtrBye) pdmNode = 0;
        }
    }
    IOLockUnlock(lock);
}
void rpcState(void *, int up) {IOLockLock(lock); rpc.up = up != 0; IOLockWakeup(lock, &rpc, false); IOLockUnlock(lock);}
void rpcReceive(void *, const uint8_t *data, uint32_t length) {  // {context, value}
    uint64_t context;
    if (length < 12) return;
    memcpy(&context, data, 8);
    IOLockLock(lock);
    if (context == rpc.context && !rpc.answered) {memcpy(&rpc.value, data + 8, 4); rpc.answered = true; IOLockWakeup(lock, &rpc, false);}
    IOLockUnlock(lock);
}

// ---- the file service ----
int rpcExchange(void *, const uint8_t message[40], int32_t *value) {
    IOLockLock(lock);
    memcpy(&rpc.context, message + 8, 8);
    rpc.answered = false;
    __asm__ volatile("dsb sy" ::: "memory");
    int rc = rpc.up ? pong_slpi_send(rpcChannel, message, 40) : -1;
    while (!rc && rpc.up && !rpc.answered) IOLockSleep(lock, &rpc, THREAD_UNINT);  // next2 is answered only when the hub wants something
    if (!rc && !rpc.answered) rc = -1;
    *value = rpc.value;
    IOLockUnlock(lock);
    __asm__ volatile("dsb sy" ::: "memory");
    return rc;
}
void rpcLog(void *, const char *what, const char *name) {IOLog("PongSensors: files: %s %s\n", what, name);}

void filesThread(void *, wait_result_t) {
    IOLockLock(lock);
    while (!rpc.up) IOLockSleep(lock, &rpc, THREAD_UNINT);
    IOLockUnlock(lock);
    // The SLPI calls pd-mapper (tms/servreg) right after fastrpc comes up; sensor_pd may not be ready yet for attach (handle 1).
    // Retry attach up to 40 times x 500 ms (20 s), matching refs/zizhan/drivers/PongPower/ZizhanSlpi.cpp:1165.
    int step = 0;
    for (unsigned attempt = 1; attempt <= 40; ++attempt) {
        files->pool_used = PONG_FRPC_CALL_BYTES;
        step = pong_frpc_serve(files);
        lastFileStep = step;
        lastFileVal = rpc.value;
        if (step != 1 || attempt == 40) break;
        if (attempt == 1 || attempt % 10 == 0) {
            const uint32_t fsr = filesBank ? *reinterpret_cast<volatile uint32_t *>(filesBank + 0x58) : 0;
            IOLog("PongSensors: files attach retry %u/40 (val=%d cbFSR=%x pdm=%u/%u)\n",
                  attempt, rpc.value, fsr, pdmAnnounced, pdmRequests);
        }
        IOSleep(500);
    }
    const uint32_t fsr = filesBank ? *reinterpret_cast<volatile uint32_t *>(filesBank + 0x58) : 0;
    IOLog("PongSensors: file service ended at step %d (val=%d cbFSR=%x): %u calls, %u opens, %u reads, %u missing, %u refused\n",
          step, lastFileVal, fsr, files->calls, files->opens, files->reads, files->missing, files->refused);
    thread_terminate(current_thread());
}
bool startThread(thread_continue_t function) {
    thread_t thread = nullptr;
    if (kernel_thread_start(function, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    return true;
}
// Everything the hub needs, before its DSP runs. NULL, or why not.
const char *prepareFiles() {
    uint8_t *tar = nullptr;
    size_t bytes = 0;
    uint64_t physical = 0;
    if (pong_fwpack_load("sensors.tar", &tar, &bytes)) return "no sensors.tar in the firmware pack";
    files = static_cast<PongFrpc *>(IOMallocZeroData(sizeof *files));
    uint8_t *pool = static_cast<uint8_t *>(pongContiguous(kPoolBytes, &physical));
    if (!files || !pool) return "no contiguous memory for the DSP";
    files->pool = pool; files->pool_bytes = kPoolBytes; files->pool_used = PONG_FRPC_CALL_BYTES;
    files->dsp_base = uint64_t(kStream & 0xf) << 32 | kPoolIova;  // the DSP takes the stream from bits 35:32
    files->tar = tar; files->tar_bytes = bytes; files->exchange = rpcExchange; files->log = rpcLog;
    const ArmSmmu4KRange range = {kPoolIova, physical, kPoolBytes, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2};
    return pongSmmuMap(kStream, &range, 1, kPoolIova + kPoolBytes, &filesBank);
}

void sensorRateCb(void *, unsigned sensor, uint32_t interval_us) {
    if (!lock) return;
    IOLockLock(lock);
    pong_ssc_set_rate(&ssc, sensor, interval_us);
    IOLockUnlock(lock);
}
void publish(unsigned kind, const uint32_t raw_bits[3], uint8_t *report, uint32_t length) {
    static IOService *device[PongSensorCount + 1];
    static bool tried[PongSensorCount + 1];
    static bool khid2Started;
    const unsigned khid = __atomic_load_n(&kernelHid, __ATOMIC_RELAXED);
    if (!khid) return;  // virtual HID fallback in backboardd reads kern.pong_sensors
    IOService *input = reinterpret_cast<IOService *>(native_hid_input_object);
    if (mode < 3 || !input || !input->getProvider()) return;
    if (khid == 2) {
        if (!khid2Started) {
            static IOService *hidResource;
            if (!hidResource) {
                OSDictionary *match = IOService::serviceMatching("IOHIDResource");
                if (match) { hidResource = IOService::copyMatchingService(match); OSSafeReleaseNULL(match); }
            }
            IOService *parent = hidResource ? hidResource : input->getProvider();
            IOLog("PongSensors: kernel HID parent=%s (hidResource=%u inputProvider=%s)\n",
                  parent ? parent->getName() : "null", unsigned(hidResource != nullptr),
                  input->getProvider() ? input->getProvider()->getName() : "null");
            khid2Started = pong_sensor_service_start(parent, sensorRateCb, nullptr);
            if (!khid2Started) return;
        }
        if (kind >= PongSensorCount) return;  // orientation is derived in backboardd from accel/BKOrientationManager
        uint32_t calBits[3];
        const uint32_t *calPtr = nullptr;
        uint32_t axisMask = 0;
        if (kind == PongGyro || kind == PongMag) {
            const unsigned ci = (kind == PongMag) ? PongCalMag : PongCalGyro;
            IOLockLock(lock);
            if (ssc.cal_valid[ci] && ssc.cal_status[ci] >= 1u) {
                memcpy(calBits, ssc.cal_bias_bits[ci], sizeof calBits);
                calPtr = calBits;
            }
            IOLockUnlock(lock);
            if (kind == PongMag) axisMask = magAxisMask;
        }
        (void)pong_sensor_service_submit(kind, raw_bits, mach_absolute_time(), calPtr, axisMask);
        return;
    }
    if (!length) return;
    if (kind == PongOrientation && !__atomic_load_n(&orientHid, __ATOMIC_RELAXED)) return;
    if (!tried[kind]) {
        tried[kind] = true;
        device[kind] = pong_motion_hid_start(kind, input->getProvider());
        IOLog("PongSensors: HID device for %s: %s\n", kind == PongOrientation ? "orientation" : pong_ssc_kind[kind].type, device[kind] ? "published" : "failed");
    }
    if (device[kind]) {
        const int r = pong_motion_hid_submit(device[kind], report, length);
        if (r == 0) __atomic_add_fetch(&hidSent[kind], 1, __ATOMIC_RELAXED);
        else {
            __atomic_add_fetch(&hidErr[kind], 1, __ATOMIC_RELAXED);
            __atomic_store_n(&hidLastErr[kind], r, __ATOMIC_RELAXED);
        }
    }
}
// A new orientation once it has held for 10 samples (0.2 s); the same one again every 10 s, for a locationd that started later.
void followOrientation(const uint8_t *accel) {
    static unsigned next, steady, turn;
    static uint64_t sent;
    const unsigned now = pong_orientation(accel, orientation);
    steady = now == next ? steady + 1 : 1;
    next = now;
    if (!now || steady < 16 || (now == orientation && nowMs() - sent < 10000)) return;
    if (now != orientation) IOLog("PongSensors: orientation %u\n", now);
    orientation = now; sent = nowMs();
    IOLockLock(lock);
    gSnap.orient = now;
    gSnap.seq++;
    IOLockUnlock(lock);
    uint8_t report[PongOrientationBytes];
    pong_orientation_report(now, turn++, mach_absolute_time(), report);
    static const uint32_t zero[3] = {0, 0, 0};
    publish(PongOrientation, zero, report, sizeof report);
}

void sensorsThread(void *, wait_result_t) {
    const char *error = nullptr;
    uint64_t said = 0;
    // The SMEM hardware mutex does not exclude our own two threads from each other, and a failed audio DSP boot stops charging:
    // its GLINK must be up (stage 12, after its last SMEM allocation) before this DSP is touched. If it failed, nothing more is started.
    unsigned adsp = 0;
    PE_parse_boot_argn("diting_adsp", &adsp, sizeof adsp);
    for (unsigned s = 0; s < 180 && adsp == 2 && native_adsp_stats[0] >= 0 && native_adsp_stats[0] < 12; ++s) IOSleep(1000);
    if (adsp == 2 && native_adsp_stats[0] < 12) {IOLog("PongSensors: off: the audio DSP is not up (stage %d)\n", native_adsp_stats[0]); goto out;}
    if (mode >= 2 && (error = prepareFiles())) {IOLog("PongSensors: off: %s\n", error); goto out;}
    pong_slpi_probe();
    if (mode < 2) {mode = 0; lock = nullptr; goto out;}   // a look only: the console may start it for real afterwards
    {
        const ShengAdspClient router = {qrtrState, qrtrReceive}, call = {rpcState, rpcReceive};
        IOLockLock(lock);
        qrtr = pong_slpi_channel("IPCRTR", 0x4400, 10, 1, &router, nullptr);
        rpcChannel = pong_slpi_channel("fastrpcglink-apps-dsp", 64, 16, 1, &call, nullptr);
        IOLockUnlock(lock);
        if (!qrtr || !rpcChannel || !startThread(filesThread)) {IOLog("PongSensors: off: no channel or thread\n"); goto out;}
    }
    for (;;) {
        Sample s;
        bool have = false;
        uint64_t deadline;
        clock_interval_to_deadline(200, kMillisecondScale, &deadline);
        IOLockLock(lock);
        pong_ssc_tick(&ssc, nowMs());
        if (ringIn == ringOut) IOLockSleepDeadline(lock, &ringIn, deadline, THREAD_UNINT);
        if (ringIn != ringOut) {s = ring[ringOut++ % 64]; have = true;}
        IOLockUnlock(lock);
        if (pong_slpi_stats[0] < 0) {IOLog("PongSensors: off: the sensor DSP failed at stage %d\n", -pong_slpi_stats[0]); goto out;}
        if (nowMs() - said > 60000) {
            said = nowMs();
            IOLog("PongSensors: dsp stage %d, found %x, started %x, reports %u, refused %u, malformed %u, dropped %u\n",
                  pong_slpi_stats[0], ssc.found, ssc.started, ssc.reports, ssc.refused, ssc.malformed, dropped);
        }
        if (!have) continue;
        uint8_t report[12];
        const uint32_t length = pong_hid_report(s.sensor, s.value, report);
        publish(s.sensor, s.value, report, length);
        if (s.sensor == PongAccel) followOrientation(report);
    }
out:
    thread_terminate(current_thread());
}
}  // namespace

extern "C" unsigned pong_sensors_mode(void) {return mode;}
extern "C" int pong_sensors_lux_milli(void) {return __atomic_load_n(&latestLuxMilli, __ATOMIC_ACQUIRE);}
extern "C" void pong_sensors27_start(void) {
    unsigned parsed = mode;
    if (lock) return;
    if (PE_parse_boot_argn("pong_sensors", &parsed, sizeof parsed)) mode = parsed;
    (void)PE_parse_boot_argn("pong_orient_hid", &orientHid, sizeof orientHid);
    (void)PE_parse_boot_argn("pong_sensors_khid", &kernelHid, sizeof kernelHid);
    (void)PE_parse_boot_argn("sns-mag-axis", &magAxisMask, sizeof magAxisMask);
    if (!mode) return;
    gSnap.lux_milli = -1;
    lock = IOLockAlloc();
    sensorsPublishSysctl();
    ssc.send = sscSend; ssc.sample = sscSample; ssc.wanted = (1u << PongSensorCount) - 1;
    ssc.cal_enabled = true;
    ssc.sample_us[PongAccel] = 20000u; ssc.sample_us[PongGyro] = 20000u; ssc.sample_us[PongMag] = 40000u;
    if (!lock || !startThread(sensorsThread)) IOLog("PongSensors: off: no lock or thread\n");
}
// The USB console's "sensors": the link's state and the latest values, in thousandths of the hub's units.
// "sensors start 1|2|3" is the boot-arg, given later; "sensors orient 0|1" toggles orientation HID delivery.
extern "C" unsigned pong_sensors_usb_command(const char *line, char *out, unsigned room) {
    if (!room) return 0;
    if (line && !strncmp(line, "sensors orient ", 15) && (line[15] == '0' || line[15] == '1') && !line[16]) {
        __atomic_store_n(&orientHid, unsigned(line[15] - '0'), __ATOMIC_RELAXED);
    }
    if (line && !strncmp(line, "sensors start ", 14) && !lock && line[14] >= '1' && line[14] <= '3' && !line[15]) {
        mode = unsigned(line[14] - '0');
        pong_sensors27_start();
    }
    if (!lock) return unsigned(strlcpy(out, "sensors off (boot-arg pong_sensors)\n", room)) < room ? unsigned(strlen(out)) : room - 1;
    int n = snprintf(out, room, "sensors dsp=%d %s found=%x started=%x khid=%u orient=%u orient_hid=%u pdm=%u/%u files=%d/%d:%u/%u/%u lux=%d cal=%x/%x:m%u(%u)/g%u(%u)\n",
                     pong_slpi_stats[0], pong_slpi_text, ssc.found, ssc.started,
                     __atomic_load_n(&kernelHid, __ATOMIC_RELAXED), orientation,
                     __atomic_load_n(&orientHid, __ATOMIC_RELAXED),
                     pdmAnnounced, pdmRequests, lastFileStep, lastFileVal,
                     files ? files->calls : 0, files ? files->opens : 0, files ? files->missing : 0,
                     pong_sensors_lux_milli(), ssc.cal_found, ssc.cal_started,
                     ssc.cal_status[PongCalMag], ssc.cal_samples[PongCalMag],
                     ssc.cal_status[PongCalGyro], ssc.cal_samples[PongCalGyro]);
    IOLockLock(lock);
    for (unsigned k = 0; k < PongSensorCount && n >= 0 && unsigned(n) < room; ++k) {
        long long v[3];
        for (unsigned i = 0; i < 3; ++i) v[i] = k == PongProximity ? latest[k].value[i] : pong_float_fixed(latest[k].value[i], 10) * 1000 / 1024;
        uint32_t ok = __atomic_load_n(&hidSent[k], __ATOMIC_RELAXED), err = __atomic_load_n(&hidErr[k], __ATOMIC_RELAXED);
        int32_t le = __atomic_load_n(&hidLastErr[k], __ATOMIC_RELAXED);
        if (__atomic_load_n(&kernelHid, __ATOMIC_RELAXED) == 2) pong_sensor_service_counters(k, &ok, &err, &le);
        n += snprintf(out + n, room - n, "%s n=%u %lld %lld %lld hid=%u/%u(%x)\n", pong_ssc_kind[k].type, latest[k].count, v[0], v[1], v[2],
                      ok, err, unsigned(le));
    }
    if (n >= 0 && unsigned(n) < room) {
        n += snprintf(out + n, room - n, "orientation hid=%u/%u(%x)\n",
                      __atomic_load_n(&hidSent[PongOrientation], __ATOMIC_RELAXED),
                      __atomic_load_n(&hidErr[PongOrientation], __ATOMIC_RELAXED),
                      unsigned(__atomic_load_n(&hidLastErr[PongOrientation], __ATOMIC_RELAXED)));
    }
    IOLockUnlock(lock);
    return n < 0 ? 0 : unsigned(n) < room ? unsigned(n) : room - 1;
}
