// SPDX-License-Identifier: BSD-2-Clause-Patent
// Userland virtual HID sensor services + iOS 27 orientation hooks for backboardd (Nothing Phone (2) "pong", SM8475).
// Replaces AppleUserHIDEventDriver (which accepts handleReport==0 without delivering usable events on 24B156).
// Adapted from refs/zizhan/userland/touch.c and refs/liuran001-pandora-ios/userland/userland/src/inject.c.
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

namespace pong_sensors_hid {

// Must match struct PongSensorSnapshot in drivers/PongSensors/PongSensors27.cpp (68 bytes, version 1).
struct Snapshot {
    uint32_t version, seq;
    uint32_t orient;       // UIDeviceOrientation 0..6
    int32_t lux_milli;     // millilux, -1 unknown
    uint32_t prox;         // 0 far, 1 near
    uint32_t accel_n, gyro_n, mag_n;
    int32_t accel_mg[3];   // Apple frame (g * 1000, flat face up z ~ -1000)
    int32_t gyro_mrad[3];  // right-hand mrad/s
    int32_t mag_mut[3];    // milli-uT
};
static_assert(sizeof(Snapshot) == 68, "PongSensorSnapshot must be 68 bytes");

using IOHIDEventRef = void *;
using IOHIDEventSystemClientRef = void *;
using IOHIDServiceClientRef = void *;

struct VirtCallbacks {
    uint64_t version;  // MUST be 2 (refs/zizhan/userland/touch.c:34)
    void (*notification)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef property);
    Boolean (*setProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value);
    CFTypeRef (*copyProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key);
    IOHIDEventRef (*copyEvent)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, IOHIDEventRef matching, uint32_t options);
    int (*setOutputEvent)(void *target, void *refcon, IOHIDServiceClientRef service, IOHIDEventRef event);
    CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, IOHIDServiceClientRef service, CFDictionaryRef matching);
};

struct VirtServiceState {
    unsigned idx;
    bool opened;
    unsigned told;
    CFMutableDictionaryRef properties;
    IOHIDEventRef lastEvent;
};

// Dynamic IOKit HID symbols (never hard-link private SPI).
struct Api {
    IOHIDEventSystemClientRef (*clientCreate)(CFAllocatorRef, int, CFDictionaryRef);
    void (*clientSchedule)(IOHIDEventSystemClientRef, dispatch_queue_t);
    IOHIDServiceClientRef (*virtCreate)(IOHIDEventSystemClientRef, CFDictionaryRef, const VirtCallbacks *, void *, void *);
    Boolean (*virtDispatch)(IOHIDServiceClientRef, IOHIDEventRef);
    Boolean (*virtRemove)(IOHIDServiceClientRef);
    IOHIDEventRef (*evAccel)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
    IOHIDEventRef (*evGyro)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
    IOHIDEventRef (*evCompass)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
    IOHIDEventRef (*evAls)(CFAllocatorRef, uint64_t, uint32_t, uint32_t);
    IOHIDEventRef (*evProx)(CFAllocatorRef, uint64_t, uint32_t, uint32_t);
    IOHIDEventRef (*evOrient)(CFAllocatorRef, uint64_t, uint32_t, uint32_t);
    IOHIDEventRef (*evVendor)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t, uint32_t);
    void (*evAppend)(IOHIDEventRef, IOHIDEventRef, uint32_t);
    void (*evSetInt)(IOHIDEventRef, uint32_t, CFIndex);
    void (*evSetDouble)(IOHIDEventRef, uint32_t, double);
};

struct CmOrientSample {
    double timestamp;
    int orientation;
};

static Api gApi;
static void (*gReportFn)(const char *, int);
static __strong id gCmManager;
static IMP gOrigStartPub, gOrigStartPriv;
static VirtServiceState gSvcStates[7];

// Apple AOP SPU DeviceMotion/Compass packet v2 (108 B), proven on iOS 27.2.1 (24B156) in OneiOS.
struct __attribute__((packed)) SpuDmV2 {
    uint8_t  version;
    int8_t   cal_level;
    uint16_t flags;
    uint64_t reserved4;
    uint32_t reserved12;
    float    raw_mag[3];
    float    quat[4];
    float    gyro[3];
    float    user_accel[3];
    float    heading;
    float    heading_acc;
    float    mag_bias[3];
    float    mag_bias_var[3];
    float    mount_angle_deg;
    uint32_t trailer;
};
static_assert(sizeof(SpuDmV2) == 108, "Apple SPU v2 packet size");

static void buildSpuCompassPacket(const Snapshot &s, SpuDmV2 &pkt) {
    memset(&pkt, 0, sizeof(pkt));
    // Apple gravity convention: accel_mg is in mG (+Z out of screen, +Y top, +X right).
    double ax = s.accel_mg[0] / 1000.0, ay = s.accel_mg[1] / 1000.0, az = s.accel_mg[2] / 1000.0;
    const double an = sqrt(ax * ax + ay * ay + az * az);
    if (an > 0.1) { ax /= an; ay /= an; az /= an; } else { ax = 0.0; ay = 0.0; az = -1.0; }
    // Down vector = gravity, Up vector = -gravity (device held flat screen-up: az < 0 -> up = (0,0,+1)).
    double ux = -ax, uy = -ay, uz = -az;
    double mx = s.mag_mut[0] / 1000.0, my = s.mag_mut[1] / 1000.0, mz = s.mag_mut[2] / 1000.0;
    const double mn = sqrt(mx * mx + my * my + mz * mz);
    // East = Mag x Up (points East when +Y is North and +Z is Up).
    double ex = my * uz - mz * uy, ey = mz * ux - mx * uz, ez = mx * uy - my * ux;
    const double en = sqrt(ex * ex + ey * ey + ez * ez);
    bool valid = (mn > 1.0 && en > 1e-3);
    double heading = 0.0;
    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
    if (valid) {
        ex /= en; ey /= en; ez /= en;
        // North = Up x East (horizontal magnetic north vector in device frame).
        const double nx = uy * ez - uz * ey, ny = uz * ex - ux * ez, nz = ux * ey - uy * ex;
        // Heading: clockwise angle from Magnetic North to device +Y (top of screen).
        heading = atan2(ey, ny) * (180.0 / 3.14159265358979323846);
        if (heading < 0.0) heading += 360.0;
        // Rotation matrix rows = [East, North, Up] -> quaternion (device-to-ENU/NWU).
        const double tr = ex + ny + uz;
        if (tr > 0.0) {
            const double S = sqrt(tr + 1.0) * 2.0;
            qw = (float)(0.25 * S);
            qx = (float)((nz - uy) / S);
            qy = (float)((ux - ez) / S);
            qz = (float)((ey - nx) / S);
        } else if (ex > ny && ex > uz) {
            const double S = sqrt(1.0 + ex - ny - uz) * 2.0;
            qw = (float)((nz - uy) / S);
            qx = (float)(0.25 * S);
            qy = (float)((nx + ey) / S);
            qz = (float)((ux + ez) / S);
        } else if (ny > uz) {
            const double S = sqrt(1.0 + ny - ex - uz) * 2.0;
            qw = (float)((ux - ez) / S);
            qx = (float)((nx + ey) / S);
            qy = (float)(0.25 * S);
            qz = (float)((uy + nz) / S);
        } else {
            const double S = sqrt(1.0 + uz - ex - ny) * 2.0;
            qw = (float)((ey - nx) / S);
            qx = (float)((ux + ez) / S);
            qy = (float)((uy + nz) / S);
            qz = (float)(0.25 * S);
        }
    }
    pkt.version = 2;
    pkt.cal_level = valid ? 4 : 0;
    // bit2=gravity, bit3=yaw, bit8=initialized (mandatory for CLCompass7!), bit9=gyroCal, bit10=compassCal, bit13=north
    pkt.flags = valid ? 0x270cu : 0x0304u;
    pkt.raw_mag[0] = (float)mx; pkt.raw_mag[1] = (float)my; pkt.raw_mag[2] = (float)mz;
    pkt.quat[0] = qx; pkt.quat[1] = qy; pkt.quat[2] = qz; pkt.quat[3] = qw;
    pkt.gyro[0] = (float)(s.gyro_mrad[0] / 1000.0);
    pkt.gyro[1] = (float)(s.gyro_mrad[1] / 1000.0);
    pkt.gyro[2] = (float)(s.gyro_mrad[2] / 1000.0);
    pkt.heading = (float)heading;
    pkt.heading_acc = valid ? 10.0f : -1.0f;
    pkt.mount_angle_deg = -1.0f;
}
static pthread_mutex_t gEventLock = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t gProxMode = 0;
static volatile uint32_t gProxForceDispatch = 0;
static unsigned gCmSent;
static bool gHooksInstalled, gStarted;

// Online radial sphere-fit hard-iron magnetometer calibration (handles pong's ~505 uT offset immediately).
// Seeds initial bias so |raw - bias| starts at ~48.5 uT (never 0,0,0), then refines bias online as phone moves.
struct MagCal {
    double filt[3], bias[3], last[3];
    bool init;
    void update(const double raw[3], double out[3]) {
        if (!init) {
            const double mag = sqrt(raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2]);
            for (int i = 0; i < 3; ++i) {
                filt[i] = last[i] = raw[i];
                if (mag > 80.0) {
                    bias[i] = raw[i] * ((mag - 48.5) / mag);
                } else {
                    bias[i] = 0.0;
                }
                out[i] = raw[i] - bias[i];
            }
            init = true;
            return;
        }
        for (int i = 0; i < 3; ++i) filt[i] = 0.75 * filt[i] + 0.25 * raw[i];
        double d[3];
        for (int i = 0; i < 3; ++i) d[i] = filt[i] - bias[i];
        const double l1 = fabs(filt[0] - last[0]) + fabs(filt[1] - last[1]) + fabs(filt[2] - last[2]);
        const double r = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (l1 >= 1.5 && r > 0.5 && r <= 400.0) {
            for (int i = 0; i < 3; ++i) last[i] = filt[i];
            const double err = r - 48.5;
            for (int i = 0; i < 3; ++i) {
                double step = err * d[i] / (r * 16.0);
                if (step > 3.0) step = 3.0;
                if (step < -3.0) step = -3.0;
                bias[i] += step;
            }
        } else if (r > 400.0) {
            for (int i = 0; i < 3; ++i) bias[i] += 0.25 * (filt[i] - bias[i]);
        }
        for (int i = 0; i < 3; ++i) out[i] = raw[i] - bias[i];
    }
};

static void logMsg(const char *msg, int status = 0) {
    if (gReportFn) gReportFn(msg, status);
}

static void cmRemember(id self) {
    if (self != nil && self != gCmManager) gCmManager = self;
}

static void cmStartPubHook(id self, SEL sel, id q, id h) {
    cmRemember(self);
    logMsg("PongSensorsHID: CoreMotion startDeviceOrientationUpdates (public)", 0);
    ((void (*)(id, SEL, id, id))gOrigStartPub)(self, sel, q, h);
}

static void cmStartPrivHook(id self, SEL sel, id q, id h) {
    cmRemember(self);
    logMsg("PongSensorsHID: CoreMotion startDeviceOrientationUpdates (private)", 0);
    ((void (*)(id, SEL, id, id))gOrigStartPriv)(self, sel, q, h);
}

static bool cmAvailHook(id, SEL) { return true; }

static void installOrientationHooks() {
    if (gHooksInstalled) return;
    gHooksInstalled = true;
    (void)dlopen("/System/Library/Frameworks/CoreMotion.framework/CoreMotion", RTLD_NOW);
    Class cm = objc_getClass("CMDeviceOrientationManager");
    if (cm) {
        if (Method m = class_getInstanceMethod(cm, sel_registerName("startDeviceOrientationUpdatesToQueue:withHandler:"))) {
            gOrigStartPub = method_setImplementation(m, (IMP)cmStartPubHook);
        }
        if (Method m = class_getInstanceMethod(cm, sel_registerName("startDeviceOrientationUpdatesPrivateToQueue:withHandler:"))) {
            gOrigStartPriv = method_setImplementation(m, (IMP)cmStartPrivHook);
        }
        if (Method m = class_getInstanceMethod(cm, sel_registerName("isDeviceOrientationAvailable"))) {
            (void)method_setImplementation(m, (IMP)cmAvailHook);
        }
        logMsg("PongSensorsHID: CMDeviceOrientationManager hooks installed", 0);
    } else {
        logMsg("PongSensorsHID: CMDeviceOrientationManager class missing", -1);
    }
}

static void sendOrientationToBackboard(int orient) {
    if (orient < 1 || orient > 6) return;
    static mach_timebase_info_data_t base;
    dispatch_async(dispatch_get_main_queue(), ^{
        Class bk = objc_getClass("BKOrientationManager");
        if (bk) {
            id mgr = ((id (*)(id, SEL))objc_msgSend)((id)bk, sel_registerName("sharedInstance"));
            if (mgr && ((bool (*)(id, SEL, SEL))objc_msgSend)(mgr, sel_registerName("respondsToSelector:"),
                                                              sel_registerName("updateDeviceOrientation:changeSource:"))) {
                ((void (*)(id, SEL, long long, long long))objc_msgSend)(
                    mgr, sel_registerName("updateDeviceOrientation:changeSource:"), (long long)orient, 2LL);
                if (gCmSent < 10) {
                    char msg[96];
                    snprintf(msg, sizeof msg, "PongSensorsHID: orient=%d -> BKOrientationManager", orient);
                    logMsg(msg, 0);
                }
            }
        }
        if (gCmManager && ((bool (*)(id, SEL, SEL))objc_msgSend)(gCmManager, sel_registerName("respondsToSelector:"),
                                                                  sel_registerName("onDeviceOrientation:"))) {
            if (!base.denom) mach_timebase_info(&base);
            CmOrientSample s = {(double)mach_absolute_time() * base.numer / base.denom / 1e9, orient};
            ((void (*)(id, SEL, const CmOrientSample *))objc_msgSend)(gCmManager, sel_registerName("onDeviceOrientation:"), &s);
            if (gCmSent < 10) {
                char msg[96];
                snprintf(msg, sizeof msg, "PongSensorsHID: orient=%d -> CMDeviceOrientationManager", orient);
                logMsg(msg, 0);
            }
        }
        gCmSent++;
    });
}

static Boolean cbSetProp(void *, void *refcon, IOHIDServiceClientRef, CFStringRef key, CFTypeRef value) {
    VirtServiceState *st = static_cast<VirtServiceState *>(refcon);
    if (!st || !key) return false;
    // Store client-set properties (ReportInterval, BatchInterval, ProximityDetectionMode, etc.) so
    // cbCopyProp echoes them back to locationd/backboardd (matching inject.c).
    if (st->properties) {
        pthread_mutex_lock(&gEventLock);
        if (value) CFDictionarySetValue(st->properties, key, value);
        else CFDictionaryRemoveValue(st->properties, key);
        pthread_mutex_unlock(&gEventLock);
    }
    if (value && CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) && CFGetTypeID(value) == CFBooleanGetTypeID()) {
        __atomic_store_n(&st->opened, CFBooleanGetValue((CFBooleanRef)value), __ATOMIC_RELEASE);
    }
    if (st->idx == 2 && (CFEqual(key, CFSTR("DetectionMode")) || CFEqual(key, CFSTR("ProximityDetectionMode")))) {
        int32_t mode = 0;
        if (value && CFGetTypeID(value) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &mode);
        }
        __atomic_store_n(&gProxMode, mode > 0 ? (uint32_t)mode : 0u, __ATOMIC_RELEASE);
        if (mode > 0) __atomic_store_n(&gProxForceDispatch, 1u, __ATOMIC_RELEASE);
        char msg[96];
        snprintf(msg, sizeof msg, "PongSensorsHID: DetectionMode=%d", mode);
        logMsg(msg, 0);
    }
    if (CFEqual(key, CFSTR("ReportInterval"))) {
        int32_t ri = 0;
        if (value && CFGetTypeID(value) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &ri);
        }
        char msg[96];
        snprintf(msg, sizeof msg, "PongSensorsHID: svc=%u ReportInterval=%d", st->idx, ri);
        logMsg(msg, 0);
    }
    if (st->told++ < 6) {
        char kbuf[64] = {};
        CFStringGetCString(key, kbuf, sizeof kbuf, kCFStringEncodingUTF8);
        char msg[128];
        snprintf(msg, sizeof msg, "PongSensorsHID: svc=%u setProperty %s", st->idx, kbuf);
        logMsg(msg, 0);
    }
    return true;
}
static CFTypeRef cbCopyProp(void *, void *refcon, IOHIDServiceClientRef, CFStringRef key) {
    VirtServiceState *st = static_cast<VirtServiceState *>(refcon);
    if (!st || !st->properties || !key) return nullptr;
    pthread_mutex_lock(&gEventLock);
    CFTypeRef v = CFDictionaryGetValue(st->properties, key);
    if (v) CFRetain(v);
    pthread_mutex_unlock(&gEventLock);
    if (!v) {
        static CFMutableSetRef sMissing;
        static pthread_mutex_t sMissMu = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&sMissMu);
        if (!sMissing) sMissing = CFSetCreateMutable(nullptr, 0, &kCFTypeSetCallBacks);
        bool reportMissing = sMissing && !CFSetContainsValue(sMissing, key) && CFSetGetCount(sMissing) < 40;
        if (reportMissing) CFSetAddValue(sMissing, key);
        pthread_mutex_unlock(&sMissMu);
        if (reportMissing) {
            char kbuf[64] = {};
            CFStringGetCString(key, kbuf, sizeof kbuf, kCFStringEncodingUTF8);
            char msg[128];
            snprintf(msg, sizeof msg, "PongSensorsHID: svc=%u missing prop %s", st->idx, kbuf);
            logMsg(msg, 0);
        }
    }
    return v;
}
static IOHIDEventRef cbCopyEvent(void *, void *refcon, IOHIDServiceClientRef, uint32_t, IOHIDEventRef, uint32_t) {
    VirtServiceState *st = static_cast<VirtServiceState *>(refcon);
    if (!st) return nullptr;
    pthread_mutex_lock(&gEventLock);
    IOHIDEventRef ev = st->lastEvent ? (IOHIDEventRef)CFRetain(st->lastEvent) : nullptr;
    pthread_mutex_unlock(&gEventLock);
    return ev;
}
static void dispatchAndCache(unsigned idx, IOHIDServiceClientRef svc, IOHIDEventRef ev) {
    if (!svc || !ev) return;
    if (idx < 7) {
        pthread_mutex_lock(&gEventLock);
        if (gSvcStates[idx].lastEvent) CFRelease(gSvcStates[idx].lastEvent);
        gSvcStates[idx].lastEvent = (IOHIDEventRef)CFRetain(ev);
        pthread_mutex_unlock(&gEventLock);
    }
    gApi.virtDispatch(svc, ev);
}
static VirtCallbacks gCbs = {
    2,            // version
    nullptr,      // notification
    cbSetProp,    // setProperty
    cbCopyProp,   // copyProperty
    cbCopyEvent,  // copyEvent
    nullptr,      // setOutputEvent
    nullptr,      // copyMatchingEvent
};

static IOHIDServiceClientRef makeService(IOHIDEventSystemClientRef client, const char *name,
                                         uint32_t page, uint32_t usage, unsigned idx) {
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef cfName = CFStringCreateWithCString(nullptr, name, kCFStringEncodingUTF8);
    CFStringRef cfTrans = (idx == 6) ? CFSTR("SPU") : CFSTR("SPI");
    CFStringRef cfMfg = CFSTR("Pong");
    int zero = 0;
    CFNumberRef cfZero = CFNumberCreate(nullptr, kCFNumberIntType, &zero);
    CFNumberRef cfPage = CFNumberCreate(nullptr, kCFNumberSInt32Type, &page);
    CFNumberRef cfUsage = CFNumberCreate(nullptr, kCFNumberSInt32Type, &usage);
    CFMutableDictionaryRef pair = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), cfPage);
    CFDictionarySetValue(pair, CFSTR("DeviceUsage"), cfUsage);
    CFTypeRef arr[1] = {pair};
    CFArrayRef pairs = CFArrayCreate(nullptr, arr, 1, &kCFTypeArrayCallBacks);

    CFDictionarySetValue(dict, CFSTR("Manufacturer"), cfMfg);
    CFDictionarySetValue(dict, CFSTR("Product"), cfName);
    CFDictionarySetValue(dict, CFSTR("Transport"), cfTrans);
    CFDictionarySetValue(dict, CFSTR("Built-In"), kCFBooleanTrue);
    CFDictionarySetValue(dict, CFSTR("PrimaryUsagePage"), cfPage);
    CFDictionarySetValue(dict, CFSTR("PrimaryUsage"), cfUsage);
    CFDictionarySetValue(dict, CFSTR("DeviceUsagePage"), cfPage);
    CFDictionarySetValue(dict, CFSTR("DeviceUsage"), cfUsage);
    CFDictionarySetValue(dict, CFSTR("DeviceUsagePairs"), pairs);
    CFDictionarySetValue(dict, CFSTR("VendorID"), cfZero);
    CFDictionarySetValue(dict, CFSTR("ProductID"), cfZero);
    CFDictionarySetValue(dict, CFSTR("ReportInterval"), cfZero);
    CFDictionarySetValue(dict, CFSTR("BatchInterval"), cfZero);
    CFDictionarySetValue(dict, CFSTR("SampleInterval"), cfZero);
    // NamiOS iOS 27.3 ALS & Proximity service properties (required by CoreBrightness & BackBoard).
    if (idx == 1) {  // ALS: Placement=1 (front; 0 triggers isRearALS), color support
        int one = 1, alsType = 8;
        CFNumberRef cfOne = CFNumberCreate(nullptr, kCFNumberIntType, &one);
        CFNumberRef cfAlsType = CFNumberCreate(nullptr, kCFNumberIntType, &alsType);
        CFDictionarySetValue(dict, CFSTR("Placement"), cfOne);
        CFDictionarySetValue(dict, CFSTR("Orientation"), cfOne);
        CFDictionarySetValue(dict, CFSTR("crgb"), cfOne);
        CFDictionarySetValue(dict, CFSTR("ColorSupport"), kCFBooleanTrue);
        CFDictionarySetValue(dict, CFSTR("ALSSensorType"), cfAlsType);
        CFRelease(cfAlsType); CFRelease(cfOne);
    } else if (idx == 2) {  // Proximity: backboardd requires Placement=1 + ProtectedAccess=false + SensorPropertySupported=true
        int one = 1;
        CFNumberRef cfOne = CFNumberCreate(nullptr, kCFNumberIntType, &one);
        CFDictionarySetValue(dict, CFSTR("Placement"), cfOne);
        CFDictionarySetValue(dict, CFSTR("DisplayIntegrated"), kCFBooleanTrue);
        CFDictionarySetValue(dict, CFSTR("ProtectedAccess"), kCFBooleanFalse);
        CFDictionarySetValue(dict, CFSTR("SensorPropertySupported"), kCFBooleanTrue);
        CFRelease(cfOne);
    } else if (idx == 6) {  // OneiOS AOP SPU Compass {0xff0c, 0x08} for stock CLCompass7
        uint32_t pvu = (page << 16) | usage;
        CFNumberRef cfPvu = CFNumberCreate(nullptr, kCFNumberSInt32Type, &pvu);
        CFTypeRef pvuArr[1] = {cfPvu};
        CFArrayRef pvuList = CFArrayCreate(nullptr, pvuArr, 1, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(dict, CFSTR("HIDDefaultBehavior"), kCFBooleanTrue);
        CFDictionarySetValue(dict, CFSTR("PrimaryVendorUsages"), pvuList);
        CFRelease(pvuList); CFRelease(cfPvu);
    }
    CFRelease(pairs); CFRelease(pair); CFRelease(cfUsage); CFRelease(cfPage); CFRelease(cfZero); CFRelease(cfName);

    VirtServiceState *st = &gSvcStates[idx];
    st->idx = idx;
    st->told = 0;
    st->properties = dict;  // retained for copyProperty()
    IOHIDServiceClientRef svc = nullptr;
    for (int attempt = 1; attempt <= 20; ++attempt) {
        __atomic_store_n(&st->opened, false, __ATOMIC_RELEASE);
        svc = gApi.virtCreate(client, dict, &gCbs, nullptr, st);
        if (!svc) break;
        for (int tenths = 0; tenths < 20 && !__atomic_load_n(&st->opened, __ATOMIC_ACQUIRE); ++tenths) {
            usleep(100000);
        }
        if (__atomic_load_n(&st->opened, __ATOMIC_ACQUIRE)) {
            char msg[128];
            snprintf(msg, sizeof msg, "PongSensorsHID: svc=%u (%s) opened=1 attempt=%d", idx, name, attempt);
            logMsg(msg, 0);
            return svc;
        }
        if (gApi.virtRemove) gApi.virtRemove(svc);
        CFRelease(svc);
        svc = nullptr;
    }
    char fmsg[128];
    snprintf(fmsg, sizeof fmsg, "PongSensorsHID: svc=%u (%s) NOT opened after 20 attempts", idx, name);
    logMsg(fmsg, -1);
    return svc;
}

static void *worker(void *) {
    pthread_setname_np("PongSensorsHID");
    void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
    if (!iokit) { logMsg("PongSensorsHID: IOKit dlopen failed", -1); return nullptr; }
    gApi.clientCreate = (decltype(gApi.clientCreate))dlsym(iokit, "IOHIDEventSystemClientCreateWithType");
    gApi.clientSchedule = (decltype(gApi.clientSchedule))dlsym(iokit, "IOHIDEventSystemClientScheduleWithDispatchQueue");
    gApi.virtCreate = (decltype(gApi.virtCreate))dlsym(iokit, "IOHIDVirtualServiceClientCreateWithCallbacks");
    gApi.virtDispatch = (decltype(gApi.virtDispatch))dlsym(iokit, "IOHIDVirtualServiceClientDispatchEvent");
    gApi.virtRemove = (decltype(gApi.virtRemove))dlsym(iokit, "IOHIDVirtualServiceClientRemove");
    gApi.evAccel = (decltype(gApi.evAccel))dlsym(iokit, "IOHIDEventCreateAccelerometerEvent");
    gApi.evGyro = (decltype(gApi.evGyro))dlsym(iokit, "IOHIDEventCreateGyroEvent");
    gApi.evCompass = (decltype(gApi.evCompass))dlsym(iokit, "IOHIDEventCreateCompassEvent");
    gApi.evAls = (decltype(gApi.evAls))dlsym(iokit, "IOHIDEventCreateAmbientLightSensorEvent");
    gApi.evProx = (decltype(gApi.evProx))dlsym(iokit, "IOHIDEventCreateProximtyEvent");  // Apple spelling: no 'i'
    gApi.evOrient = (decltype(gApi.evOrient))dlsym(iokit, "IOHIDEventCreateDeviceOrientationEventWithUsage");
    gApi.evVendor = (decltype(gApi.evVendor))dlsym(iokit, "IOHIDEventCreateVendorDefinedEvent");
    gApi.evAppend = (decltype(gApi.evAppend))dlsym(iokit, "IOHIDEventAppendEvent");
    gApi.evSetInt = (decltype(gApi.evSetInt))dlsym(iokit, "IOHIDEventSetIntegerValue");
    gApi.evSetDouble = (decltype(gApi.evSetDouble))dlsym(iokit, "IOHIDEventSetDoubleValue");

    if (!gApi.clientCreate || !gApi.clientSchedule || !gApi.virtCreate || !gApi.virtDispatch || !gApi.evSetInt) {
        logMsg("PongSensorsHID: missing IOHIDVirtualServiceClient symbols", -1);
        return nullptr;
    }

    // Always create all 6 userland IOHIDVirtualServiceClient services (orient, ALS, prox, gyro, mag, accel)
    // fed from kern.pong_sensors (v1 or v2), because iOS 27 AppleUserHIDEventDriver drops kernel sensor events.
    IOHIDEventSystemClientRef client = nullptr;
    IOHIDServiceClientRef sOrient = nullptr, sAls = nullptr, sProx = nullptr, sGyro = nullptr, sMag = nullptr, sAccel = nullptr, sSpuCompass = nullptr;
    for (int attempt = 0; attempt < 20 && !sAccel; ++attempt) {
        if (attempt) sleep(1);
        for (int ctype : {2, 1}) {  // SIMPLE, RATE_CONTROLLED
            client = gApi.clientCreate(nullptr, ctype, nullptr);
            if (!client) continue;
            dispatch_queue_t q = dispatch_queue_create("pong.sensors.hid", nullptr);
            gApi.clientSchedule(client, q);
            // Register raw motion sensors + OneiOS AOP SPU compass BEFORE orientation/ALS/proximity.
            if (gApi.evAccel) sAccel = makeService(client, "Pong accelerometer", 0xff00, 0x0003, 5);
            if (gApi.evGyro) sGyro = makeService(client, "Pong gyroscope", 0xff00, 0x0009, 3);
            if (gApi.evCompass) sMag = makeService(client, "Pong compass", 0xff00, 0x000a, 4);
            if (gApi.evVendor) sSpuCompass = makeService(client, "Pong SPU compass", 0xff0c, 0x0008, 6);
            if (gApi.evOrient && gApi.evVendor) sOrient = makeService(client, "Pong orientation", 0x0020, 0x008a, 0);
            if (gApi.evAls) sAls = makeService(client, "Pong ambient light", 0xff00, 0x0004, 1);
            if (gApi.evProx) sProx = makeService(client, "Pong proximity", 0xff00, 0x0008, 2);
            if (sAccel) break;
            if (sSpuCompass) gApi.virtRemove(sSpuCompass);
            if (sMag) gApi.virtRemove(sMag);
            if (sGyro) gApi.virtRemove(sGyro);
            if (sProx) gApi.virtRemove(sProx);
            if (sAls) gApi.virtRemove(sAls);
            if (sOrient) gApi.virtRemove(sOrient);
            sSpuCompass = sMag = sGyro = sProx = sAls = sOrient = nullptr;
            CFRelease(client); client = nullptr;
        }
    }
    char ready[192];
    snprintf(ready, sizeof ready, "PongSensorsHID: services orient=%d als=%d prox=%d gyro=%d mag=%d accel=%d spu_compass=%d",
             !!sOrient, !!sAls, !!sProx, !!sGyro, !!sMag, !!sAccel, !!sSpuCompass);
    logMsg(ready, sAccel ? 0 : -1);
    if (!sAccel) return nullptr;

    uint32_t lastAccel = 0, lastGyro = 0, lastMag = 0, lastOrient = 0, lastProx = UINT32_MAX;
    int32_t lastLux = -999;
    uint64_t lastOrientTs = 0, lastAlsTs = 0, lastProxTs = 0;

    for (;;) {
        Snapshot s = {};
        size_t n = sizeof s;
        if (sysctlbyname("kern.pong_sensors", &s, &n, nullptr, 0) != 0 || n != sizeof s || (s.version != 1 && s.version != 2)) {
            usleep(200000);
            continue;
        }
        bool anyChanged = false;
        const uint64_t now = mach_absolute_time();
        if (s.accel_n != lastAccel && sAccel) {
            lastAccel = s.accel_n; anyChanged = true;
            IOHIDEventRef ev = gApi.evAccel(nullptr, now, s.accel_mg[0] / 1000.0, s.accel_mg[1] / 1000.0, s.accel_mg[2] / 1000.0, 0);
            if (ev) { gApi.evSetInt(ev, 0x4, 1); dispatchAndCache(5, sAccel, ev); CFRelease(ev); }
        }
        if (s.gyro_n != lastGyro && sGyro) {
            lastGyro = s.gyro_n; anyChanged = true;
            // rad/s (matching inject.c:1092,1403; CoreMotion/locationd fusion expects rad/s)
            IOHIDEventRef ev = gApi.evGyro(nullptr, now, s.gyro_mrad[0] / 1000.0, s.gyro_mrad[1] / 1000.0, s.gyro_mrad[2] / 1000.0, 0);
            if (ev) { gApi.evSetInt(ev, 0x4, 1); dispatchAndCache(3, sGyro, ev); CFRelease(ev); }
        }
        if (s.mag_n != lastMag && (sMag || sSpuCompass)) {
            lastMag = s.mag_n; anyChanged = true;
            if (sMag) {
                IOHIDEventRef ev = gApi.evCompass(nullptr, now, s.mag_mut[0] / 1000.0, s.mag_mut[1] / 1000.0, s.mag_mut[2] / 1000.0, 0);
                if (ev) { gApi.evSetInt(ev, 0x4, 1); dispatchAndCache(4, sMag, ev); CFRelease(ev); }
            }
            if (sSpuCompass && gApi.evVendor) {
                SpuDmV2 pkt;
                buildSpuCompassPacket(s, pkt);
                IOHIDEventRef ev = gApi.evVendor(nullptr, now, 0xff0c, 0x0008, 0,
                                                 reinterpret_cast<const uint8_t *>(&pkt), sizeof(pkt), 0);
                if (ev) { gApi.evSetInt(ev, 0x4, 1); dispatchAndCache(6, sSpuCompass, ev); CFRelease(ev); }
            }
        }
        // ALS: 0.01 lux floor (CoreBrightness drops zeroed events) + periodic repost (beats 250 ms FirstALSSampleTimeout on wake).
        if (s.lux_milli >= 0 && sAls && (s.lux_milli != lastLux || now - lastAlsTs > 200000000ULL)) {
            if (s.lux_milli != lastLux) anyChanged = true;
            lastLux = s.lux_milli;
            lastAlsTs = now;
            const int32_t clampedMilli = s.lux_milli < 10 ? 10 : s.lux_milli;
            const uint32_t lux = (uint32_t)(clampedMilli / 1000);
            IOHIDEventRef ev = gApi.evAls(nullptr, now, lux, 0);
            if (ev) {
                gApi.evSetInt(ev, 0x4, 1);
                gApi.evSetInt(ev, 0xc0000, lux);
                gApi.evSetInt(ev, 0xc0006, 0);
                if (gApi.evSetDouble) gApi.evSetDouble(ev, 0xc000b, clampedMilli / 1000.0);
                dispatchAndCache(1, sAls, ev);
                CFRelease(ev);
            }
        }
        const bool proxForce = __atomic_exchange_n(&gProxForceDispatch, 0u, __ATOMIC_ACQ_REL) != 0;
        const uint32_t proxModeVal = __atomic_load_n(&gProxMode, __ATOMIC_ACQUIRE);
        const bool proxActive = proxModeVal != 0;
        const bool proxPeriodic = proxActive && (now - lastProxTs > 250000000ULL);
        if (sProx && ((proxActive && s.prox != lastProx) || proxForce || proxPeriodic)) {
            const bool proxChanged = (s.prox != lastProx);
            if (proxChanged) {
                anyChanged = true;
                char pmsg[96];
                snprintf(pmsg, sizeof pmsg, "PongSensorsHID: prox=%u mode=%u", s.prox, (unsigned)proxModeVal);
                logMsg(pmsg, 0);
            }
            lastProx = s.prox;
            lastProxTs = now;
            // 0x441 = LargeBodyContact (0x01) | Receiver (0x40) | CrudeMonitoring (0x400), plus isBuiltIn & level.
            IOHIDEventRef ev = gApi.evProx(nullptr, now, s.prox ? 0x441u : 0u, 0);
            if (ev) {
                gApi.evSetInt(ev, 0x4, 1);
                gApi.evSetInt(ev, 0xE0001, s.prox ? 1 : 0);
                dispatchAndCache(2, sProx, ev);
                CFRelease(ev);
            }
        }
        if (s.orient >= 1 && s.orient <= 6 && (s.orient != lastOrient || now - lastOrientTs > 500000000ULL)) {
            const bool changed = s.orient != lastOrient;
            if (changed) anyChanged = true;
            lastOrient = s.orient;
            lastOrientTs = now;
            if (sOrient) {
                IOHIDEventRef ev = gApi.evOrient(nullptr, now, 100u + s.orient, 0);
                if (ev) {
                    uint8_t ts[8];
                    for (int i = 0; i < 8; ++i) ts[i] = (uint8_t)(now >> (8 * i));
                    IOHIDEventRef child = gApi.evVendor(nullptr, now, 0xff15, 2, 0, ts, 8, 0);
                    if (child && gApi.evAppend) { gApi.evAppend(ev, child, 0); CFRelease(child); }
                    gApi.evSetInt(ev, 0x4, 1);
                    dispatchAndCache(0, sOrient, ev);
                    CFRelease(ev);
                }
            }
            if (changed) sendOrientationToBackboard((int)s.orient);
        }
        usleep((anyChanged || proxActive) ? 25000 : 100000);  // 40 Hz when active, 10 Hz when idle to cut wakeups
    }
    return nullptr;
}

static void start(void (*reportFn)(const char *, int)) {
    if (gStarted || strcmp(getprogname(), "backboardd")) return;
    gStarted = true;
    gReportFn = reportFn;
    installOrientationHooks();
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&th, &attr, worker, nullptr);
    pthread_attr_destroy(&attr);
}

}  // namespace pong_sensors_hid
