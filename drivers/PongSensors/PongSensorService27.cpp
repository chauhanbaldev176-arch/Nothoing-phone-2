/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real in-kernel IOHIDEventService sensor subclasses for pong (SM8475, iOS 27.2.1 / 24B156).
 * Compiled with -mgeneral-regs-only (zero FP/SIMD) and audited 219/219 PAC slots against
 * configs/hid-event-service-24B156.json (extracted from iPhone18,2 kernelcache f6f31ac4...). */
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include "PongSensorService27.h"
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <mach/kmod.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_sensor_service_static_init(void) __asm__("__GLOBAL__sub_I_PongSensorService27.cpp");

static_assert(sizeof(IOHIDEventService) == 0xc8, "IOHIDEventService instance size must be 0xc8 (24B156)");

namespace {

static bool appendUsagePair(OSArray *pairs, uint32_t page, uint32_t usage) {
    OSDictionary *pair = OSDictionary::withCapacity(2);
    OSNumber *up = OSNumber::withNumber((unsigned long long)page, 32);
    OSNumber *u  = OSNumber::withNumber((unsigned long long)usage, 32);
    bool ok = pair && up && u &&
              pair->setObject(kIOHIDDeviceUsagePageKey, up) &&
              pair->setObject(kIOHIDDeviceUsageKey, u) &&
              pairs->setObject(pair);
    OSSafeReleaseNULL(u);
    OSSafeReleaseNULL(up);
    OSSafeReleaseNULL(pair);
    return ok;
}

static OSArray *makeUsagePairs(uint32_t page, uint32_t usage) {
    OSArray *pairs = OSArray::withCapacity(1);
    if (!pairs) return nullptr;
    if (!appendUsagePair(pairs, page, usage)) { OSSafeReleaseNULL(pairs); return nullptr; }
    return pairs;
}

static uint32_t clampUs(uint32_t us, uint32_t lo, uint32_t hi) {
    if (!us) return 0u;
    if (us < lo) return lo;
    if (us > hi) return hi;
    return us;
}

static bool extractInterval(OSObject *props, uint32_t lo, uint32_t hi, uint32_t *outUs) {
    if (!props || !outUs) return false;
    OSDictionary *dict = OSDynamicCast(OSDictionary, props);
    if (!dict) return false;
    OSNumber *num = OSDynamicCast(OSNumber, dict->getObject("ReportInterval"));
    if (!num) return false;
    *outUs = clampUs(num->unsigned32BitValue(), lo, hi);
    return true;
}

static void logSetPropKeys(const char *name, uint32_t hit, OSObject *props) {
    OSDictionary *dict = OSDynamicCast(OSDictionary, props);
    if (!dict) { IOLog("PongSensors: %s setProperties#%u (non-dict)\n", name, hit); return; }
    OSCollectionIterator *it = OSCollectionIterator::withCollection(dict);
    if (!it) return;
    while (OSObject *ko = it->getNextObject()) {
        const OSSymbol *sym = OSDynamicCast(OSSymbol, ko);
        const char *k = sym ? sym->getCStringNoCopy() : "?";
        OSObject *vo = dict->getObject(k);
        if (OSNumber *n = OSDynamicCast(OSNumber, vo))
            IOLog("PongSensors: %s setProperties#%u %s=%llu\n", name, hit, k, n->unsigned64BitValue());
        else if (OSBoolean *b = OSDynamicCast(OSBoolean, vo))
            IOLog("PongSensors: %s setProperties#%u %s=%s\n", name, hit, k, b->getValue() ? "true" : "false");
        else
            IOLog("PongSensors: %s setProperties#%u %s=<%s>\n", name, hit, k, vo ? vo->getMetaClass()->getClassName() : "null");
    }
    it->release();
}

static void applyCommonProps(IOHIDEventService *svc, uint32_t page, uint32_t usage,
                             uint32_t locId, uint32_t intervalUs, const char *flagKey,
                             OSString *transport, OSString *product, OSArray *pairs) {
    svc->setProperty("Built-In", kOSBooleanTrue);
    svc->setProperty("HIDDefaultBehavior", kOSBooleanTrue);
    if (transport) svc->setProperty("Transport", transport);
    if (product) svc->setProperty("Product", product);
    svc->setProperty("PrimaryUsagePage", (unsigned long long)page, 32);
    svc->setProperty("PrimaryUsage", (unsigned long long)usage, 32);
    svc->setProperty("DeviceUsagePage", (unsigned long long)page, 32);
    svc->setProperty("DeviceUsage", (unsigned long long)usage, 32);
    if (pairs) svc->setProperty(kIOHIDDeviceUsagePairsKey, pairs);
    svc->setProperty("LocationID", (unsigned long long)locId, 32);
    svc->setProperty("ReportInterval", (unsigned long long)intervalUs, 32);
    svc->setProperty("BatchInterval", 0ULL, 32);
    svc->setProperty("SensorPropertySupported", (unsigned long long)3u, 32);
    if (flagKey) svc->setProperty(flagKey, kOSBooleanTrue);
}

struct VecJob {
    int32_t x, y, z;
    uint64_t ts;
    IOReturn result;
};

struct ScalarJob {
    uint32_t v0, v1;
    uint64_t ts;
    IOReturn result;
};

} // namespace

/* ==================== PongAccelService (0xFF00 / 0x0003) ==================== */
class PongAccelService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongAccelService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    PongSensorRateCb rateCb = nullptr; void *rateCtx = nullptr;
    volatile uint32_t intervalUs = 20000u, okCount = 0, errCount = 0, propHits = 0;
    volatile int32_t lastErr = 0;
    uint32_t seq = 0;

    static IOReturn action(OSObject *owner, void *arg0, void *, void *, void *) {
        auto *self = OSDynamicCast(PongAccelService, owner);
        auto *job = static_cast<VecJob *>(arg0);
        if (!self || !job) return kIOReturnBadArgument;
        IOHIDEvent *ev = IOHIDEvent::accelerometerEvent(job->ts ? job->ts : mach_absolute_time(),
                                                        job->x, job->y, job->z, 0, 0, ++self->seq, 0);
        if (!ev) { self->errCount = self->errCount + 1; self->lastErr = kIOReturnNoMemory; return job->result = kIOReturnNoMemory; }
        self->dispatchEvent(ev, 0);
        ev->release();
        self->okCount = self->okCount + 1;
        return job->result = kIOReturnSuccess;
    }
public:
    void setRateCb(PongSensorRateCb cb, void *ctx) { rateCb = cb; rateCtx = ctx; }
    int deliver(int32_t x, int32_t y, int32_t z, uint64_t ts) {
        if (!loop) return kIOReturnNotReady;
        VecJob j = {x, y, z, ts, kIOReturnError};
        IOReturn st = loop->runAction(&PongAccelService::action, this, &j);
        if (st) { errCount = errCount + 1; lastErr = st; return st; }
        return j.result;
    }
    void counters(uint32_t *ok, uint32_t *err, int32_t *last) const { *ok = okCount; *err = errCount; *last = lastErr; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOReturn setProperties(OSObject *props) override {
        uint32_t nu = 0;
        const bool got = extractInterval(props, 5000u, 100000u, &nu);
        if (propHits < 4) { propHits = propHits + 1; logSetPropKeys("accel", propHits, props); }
        if (got) {
            uint32_t prev = __atomic_exchange_n(&intervalUs, nu, __ATOMIC_ACQ_REL);
            setProperty("ReportInterval", (unsigned long long)nu, 32);
            if (rateCb && nu != prev) rateCb(rateCtx, 0, nu);
        }
        return IOHIDEventService::setProperties(props);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPU");
        product = OSString::withCString("Pong Accelerometer");
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_ACCEL);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_ACCEL, PONG_SNS_LOCATION_ACCEL, intervalUs, "SupportsAccelEvents", transport, product, pairs);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return PONG_SNS_LOCATION_ACCEL; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return intervalUs; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_ACCEL; }
};
OSDefineMetaClassAndStructors(PongAccelService, IOHIDEventService)

/* ==================== PongGyroService (0xFF00 / 0x0009) ==================== */
class PongGyroService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongGyroService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    PongSensorRateCb rateCb = nullptr; void *rateCtx = nullptr;
    volatile uint32_t intervalUs = 20000u, okCount = 0, errCount = 0, propHits = 0;
    volatile int32_t lastErr = 0;
    uint32_t seq = 0;

    static IOReturn action(OSObject *owner, void *arg0, void *, void *, void *) {
        auto *self = OSDynamicCast(PongGyroService, owner);
        auto *job = static_cast<VecJob *>(arg0);
        if (!self || !job) return kIOReturnBadArgument;
        IOHIDEvent *ev = IOHIDEvent::gyroEvent(job->ts ? job->ts : mach_absolute_time(),
                                               job->x, job->y, job->z, 0, 0, ++self->seq, 0);
        if (!ev) { self->errCount = self->errCount + 1; self->lastErr = kIOReturnNoMemory; return job->result = kIOReturnNoMemory; }
        self->dispatchEvent(ev, 0);
        ev->release();
        self->okCount = self->okCount + 1;
        return job->result = kIOReturnSuccess;
    }
public:
    void setRateCb(PongSensorRateCb cb, void *ctx) { rateCb = cb; rateCtx = ctx; }
    int deliver(int32_t x, int32_t y, int32_t z, uint64_t ts) {
        if (!loop) return kIOReturnNotReady;
        VecJob j = {x, y, z, ts, kIOReturnError};
        IOReturn st = loop->runAction(&PongGyroService::action, this, &j);
        if (st) { errCount = errCount + 1; lastErr = st; return st; }
        return j.result;
    }
    void counters(uint32_t *ok, uint32_t *err, int32_t *last) const { *ok = okCount; *err = errCount; *last = lastErr; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOReturn setProperties(OSObject *props) override {
        uint32_t nu = 0;
        const bool got = extractInterval(props, 5000u, 100000u, &nu);
        if (propHits < 4) { propHits = propHits + 1; logSetPropKeys("gyro", propHits, props); }
        if (got) {
            uint32_t prev = __atomic_exchange_n(&intervalUs, nu, __ATOMIC_ACQ_REL);
            setProperty("ReportInterval", (unsigned long long)nu, 32);
            if (rateCb && nu != prev) rateCb(rateCtx, 1, nu);
        }
        return IOHIDEventService::setProperties(props);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPU");
        product = OSString::withCString("Pong Gyroscope");
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_GYRO);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_GYRO, PONG_SNS_LOCATION_GYRO, intervalUs, "SupportsGyroEvents", transport, product, pairs);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return PONG_SNS_LOCATION_GYRO; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return intervalUs; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_GYRO; }
};
OSDefineMetaClassAndStructors(PongGyroService, IOHIDEventService)

/* ==================== PongCompassService (0xFF00 / 0x000A) ==================== */
class PongCompassService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongCompassService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    PongSensorRateCb rateCb = nullptr; void *rateCtx = nullptr;
    volatile uint32_t intervalUs = 40000u, okCount = 0, errCount = 0, propHits = 0;
    volatile int32_t lastErr = 0;
    uint32_t seq = 0;

    static IOReturn action(OSObject *owner, void *arg0, void *, void *, void *) {
        auto *self = OSDynamicCast(PongCompassService, owner);
        auto *job = static_cast<VecJob *>(arg0);
        if (!self || !job) return kIOReturnBadArgument;
        IOHIDEvent *ev = IOHIDEvent::compassEvent(job->ts ? job->ts : mach_absolute_time(),
                                                  job->x, job->y, job->z, 0, 0, ++self->seq, 0);
        if (!ev) { self->errCount = self->errCount + 1; self->lastErr = kIOReturnNoMemory; return job->result = kIOReturnNoMemory; }
        self->dispatchEvent(ev, 0);
        ev->release();
        self->okCount = self->okCount + 1;
        return job->result = kIOReturnSuccess;
    }
public:
    void setRateCb(PongSensorRateCb cb, void *ctx) { rateCb = cb; rateCtx = ctx; }
    int deliver(int32_t x, int32_t y, int32_t z, uint64_t ts) {
        if (!loop) return kIOReturnNotReady;
        VecJob j = {x, y, z, ts, kIOReturnError};
        IOReturn st = loop->runAction(&PongCompassService::action, this, &j);
        if (st) { errCount = errCount + 1; lastErr = st; return st; }
        return j.result;
    }
    void counters(uint32_t *ok, uint32_t *err, int32_t *last) const { *ok = okCount; *err = errCount; *last = lastErr; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOReturn setProperties(OSObject *props) override {
        uint32_t nu = 0;
        const bool got = extractInterval(props, 20000u, 100000u, &nu);
        if (propHits < 4) { propHits = propHits + 1; logSetPropKeys("compass", propHits, props); }
        if (got) {
            uint32_t prev = __atomic_exchange_n(&intervalUs, nu, __ATOMIC_ACQ_REL);
            setProperty("ReportInterval", (unsigned long long)nu, 32);
            if (rateCb && nu != prev) rateCb(rateCtx, 2, nu);
        }
        return IOHIDEventService::setProperties(props);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPU");
        product = OSString::withCString("Pong Compass");
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_COMPASS);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_COMPASS, PONG_SNS_LOCATION_MAG, intervalUs, "SupportsCompassEvents", transport, product, pairs);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return PONG_SNS_LOCATION_MAG; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return intervalUs; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_COMPASS; }
};
OSDefineMetaClassAndStructors(PongCompassService, IOHIDEventService)

/* ==================== PongAlsService (0xFF00 / 0x0004) ==================== */
class PongAlsService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongAlsService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    PongSensorRateCb rateCb = nullptr; void *rateCtx = nullptr;
    volatile uint32_t intervalUs = 250000u, okCount = 0, errCount = 0, lastLux = 100u, lastAdc = 100u, propHits = 0;
    volatile uint64_t lastTs = 0;
    volatile int32_t lastErr = 0;

    static IOReturn action(OSObject *owner, void *arg0, void *, void *, void *) {
        auto *self = OSDynamicCast(PongAlsService, owner);
        auto *job = static_cast<ScalarJob *>(arg0);
        if (!self || !job) return kIOReturnBadArgument;
        uint32_t lux = job->v0 ? job->v0 : 1u;  /* NamiOS: never emit 0 lux (CoreBrightness drops zeroed events) */
        if (lux > 1000000u) lux = 1000000u;
        const uint64_t ts = job->ts ? job->ts : mach_absolute_time();
        __atomic_store_n(&self->lastLux, lux, __ATOMIC_RELEASE);
        __atomic_store_n(&self->lastAdc, job->v1, __ATOMIC_RELEASE);
        __atomic_store_n(&self->lastTs, ts, __ATOMIC_RELEASE);
        IOHIDEvent *ev = IOHIDEvent::ambientLightSensorEvent(ts, lux, lux, job->v1, 0, 0, 0);
        if (!ev) { self->errCount = self->errCount + 1; self->lastErr = kIOReturnNoMemory; return job->result = kIOReturnNoMemory; }
        self->dispatchEvent(ev, 0);
        ev->release();
        self->okCount = self->okCount + 1;
        return job->result = kIOReturnSuccess;
    }
public:
    void setRateCb(PongSensorRateCb cb, void *ctx) { rateCb = cb; rateCtx = ctx; }
    int deliver(uint32_t lux, uint32_t rawAdc, uint64_t ts) {
        if (!loop) return kIOReturnNotReady;
        ScalarJob j = {lux, rawAdc, ts, kIOReturnError};
        IOReturn st = loop->runAction(&PongAlsService::action, this, &j);
        if (st) { errCount = errCount + 1; lastErr = st; return st; }
        return j.result;
    }
    void counters(uint32_t *ok, uint32_t *err, int32_t *last) const { *ok = okCount; *err = errCount; *last = lastErr; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOReturn setProperties(OSObject *props) override {
        uint32_t nu = 0;
        const bool got = extractInterval(props, 100000u, 1000000u, &nu);
        if (propHits < 4) { propHits = propHits + 1; logSetPropKeys("als", propHits, props); }
        if (got) {
            uint32_t prev = __atomic_exchange_n(&intervalUs, nu, __ATOMIC_ACQ_REL);
            setProperty("ReportInterval", (unsigned long long)nu, 32);
            if (rateCb && nu != prev) rateCb(rateCtx, 3, nu);
        }
        return IOHIDEventService::setProperties(props);
    }
    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching, IOOptionBits options) override {
        if (type == PONG_HID_EVENT_TYPE_ALS) {
            const uint64_t ts = __atomic_load_n(&lastTs, __ATOMIC_ACQUIRE);
            const uint32_t lux = ts ? __atomic_load_n(&lastLux, __ATOMIC_RELAXED) : 100u;
            const uint32_t adc = ts ? __atomic_load_n(&lastAdc, __ATOMIC_RELAXED) : 0u;
            return IOHIDEvent::ambientLightSensorEvent(ts ? ts : mach_absolute_time(), lux ? lux : 1u, lux ? lux : 1u, adc, 0, 0, 0);
        }
        return IOHIDEventService::copyEvent(type, matching, options);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPU");
        product = OSString::withCString("Pong Ambient Light");
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_ALS);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_ALS, PONG_SNS_LOCATION_ALS, intervalUs, nullptr, transport, product, pairs);
        /* NamiOS/Elden iOS 27 ALS properties: Placement=1 (front; 0 triggers isRearALS). Omit ColorSupport until XYZ data exists. */
        setProperty("Placement", 1ULL, 32);
        setProperty("Orientation", 1ULL, 32);
        setProperty("ALSSensorType", 1ULL, 32);
        setProperty("ALSFastIntegrationTime", 100000ULL, 32);
        setProperty("ALSSuperFastIntegrationTime", 100000ULL, 32);
        setProperty("ALSSlowIntegrationTime", 250000ULL, 32);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return PONG_SNS_LOCATION_ALS; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return intervalUs; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_ALS; }
};
OSDefineMetaClassAndStructors(PongAlsService, IOHIDEventService)

/* ==================== PongProximityService (0xFF00 / 0x0008) ==================== */
class PongProximityService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongProximityService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    volatile uint32_t intervalUs = 100000u, okCount = 0, errCount = 0, lastNear = 0, propHits = 0;
    volatile int32_t lastErr = 0;

    static IOReturn action(OSObject *owner, void *arg0, void *, void *, void *) {
        auto *self = OSDynamicCast(PongProximityService, owner);
        auto *job = static_cast<ScalarJob *>(arg0);
        if (!self || !job) return kIOReturnBadArgument;
        self->lastNear = job->v0 ? 1u : 0u;
        const uint32_t mask = self->lastNear ? PONG_HID_PROX_MASK_NEAR : 0u;
        IOHIDEvent *ev = IOHIDEvent::proximityEvent(job->ts ? job->ts : mach_absolute_time(), mask, self->lastNear ? 1u : 0u, 0);
        if (!ev) { self->errCount = self->errCount + 1; self->lastErr = kIOReturnNoMemory; return job->result = kIOReturnNoMemory; }
        self->dispatchEvent(ev, 0);
        ev->release();
        self->okCount = self->okCount + 1;
        return job->result = kIOReturnSuccess;
    }
public:
    int deliver(uint32_t near, uint64_t ts) {
        if (!loop) return kIOReturnNotReady;
        ScalarJob j = {near, 0, ts, kIOReturnError};
        IOReturn st = loop->runAction(&PongProximityService::action, this, &j);
        if (st) { errCount = errCount + 1; lastErr = st; return st; }
        return j.result;
    }
    void counters(uint32_t *ok, uint32_t *err, int32_t *last) const { *ok = okCount; *err = errCount; *last = lastErr; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOReturn setProperties(OSObject *props) override {
        if (propHits < 4) { propHits = propHits + 1; logSetPropKeys("prox", propHits, props); }
        return IOHIDEventService::setProperties(props);
    }
    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching, IOOptionBits options) override {
        if (type == PONG_HID_EVENT_TYPE_PROXIMITY) {
            const uint32_t mask = lastNear ? PONG_HID_PROX_MASK_NEAR : 0u;
            return IOHIDEvent::proximityEvent(mach_absolute_time(), mask, lastNear ? 1u : 0u, 0);
        }
        return IOHIDEventService::copyEvent(type, matching, options);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPU");
        product = OSString::withCString("Pong Proximity");
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_PROX);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_PROX, PONG_SNS_LOCATION_PROX, intervalUs, nullptr, transport, product, pairs);
        /* NamiOS: required by BackBoard to prevent -[NSNull applyUIMode:] crash loops. */
        setProperty("DisplayIntegrated", kOSBooleanTrue);
        setProperty("ProtectedAccess", kOSBooleanFalse);
        setProperty("SensorPropertySupported", kOSBooleanTrue);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return PONG_SNS_LOCATION_PROX; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return intervalUs; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_PROX; }
};
OSDefineMetaClassAndStructors(PongProximityService, IOHIDEventService)

/* ==================== PongTemperatureService (0xFF00 / 0x0005) ====================
 * iOS's thermalmonitord wants the two sensors that V54AP-Info.plist names; without them it rebuilt its whole HID connection every 5 s
 * (calls-104). This phone has neither part, so both give the nearest measured one, the battery's thermistor. It is only read on request. */
extern "C" volatile int32_t native_battery_stats[16];   /* [4]: 0.01 C */
class PongTemperatureService : public IOHIDEventService {
    OSDeclareDefaultStructors(PongTemperatureService)
    IOWorkLoop *loop = nullptr;
    OSString *transport = nullptr, *product = nullptr;
    OSArray *pairs = nullptr;
    const char *name = nullptr;
    uint32_t location = 0;
public:
    bool initWithName(const char *productName, uint32_t locationId) { name = productName; location = locationId; return init(); }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching, IOOptionBits options) override {
        if (type == PONG_HID_EVENT_TYPE_TEMPERATURE)
            return IOHIDEvent::temperatureEvent(mach_absolute_time(), pong_sns_centi_to_q16(native_battery_stats[4]), 0);
        return IOHIDEventService::copyEvent(type, matching, options);
    }
protected:
    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        loop = IOWorkLoop::workLoop();
        transport = OSString::withCString("SPMI");
        product = OSString::withCString(name);
        pairs = makeUsagePairs(PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_TEMPERATURE);
        if (!loop || !transport || !product || !pairs) return false;
        applyCommonProps(this, PONG_HID_PAGE_APPLE_VENDOR, PONG_HID_USAGE_APPLE_TEMPERATURE, location, 1000000u, nullptr, transport, product, pairs);
        return true;
    }
    void handleStop(IOService *provider) override { IOHIDEventService::handleStop(provider); }
    void free() override { OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(product); OSSafeReleaseNULL(transport); OSSafeReleaseNULL(loop); IOHIDEventService::free(); }
    OSString *getTransport() override { return transport; }
    OSString *getProduct() override { return product; }
    UInt32 getLocationID() override { return location; }
    OSArray *getReportElements() override { return nullptr; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getReportInterval() override { return 1000000u; }
    UInt32 getPrimaryUsagePage() override { return PONG_HID_PAGE_APPLE_VENDOR; }
    UInt32 getPrimaryUsage() override { return PONG_HID_USAGE_APPLE_TEMPERATURE; }
};
OSDefineMetaClassAndStructors(PongTemperatureService, IOHIDEventService)

/* ==================== Registration & Dispatch API ==================== */
static bool gRegistered, gStarted;
static PongAccelService *gAccel;
static PongGyroService *gGyro;
static PongCompassService *gMag;
static PongAlsService *gAls;
static PongProximityService *gProx;
static PongMagBiasState gMagBias;
static PongTemperatureService *gTemperature[2];

extern "C" bool pong_sensor_service_register(void) {
    if (gRegistered) return true;
    const OSSymbol *sym = OSSymbol::withCStringNoCopy("IOHIDEventService");
    const OSMetaClass *mc = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
    OSSafeReleaseNULL(sym);
    if (!mc) {
        IOLog("PongSensors: IOHIDEventService metaclass absent; kernel sensors disabled\n");
        return false;
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("PongSensors: OSMetaClass::preModLoad failed; kernel sensors disabled\n");
        return false;
    }
    pong_sensor_service_static_init();
    const kern_return_t kr = OSMetaClass::postModLoad(handle);
    if (kr != KERN_SUCCESS) {
        IOLog("PongSensors: OSMetaClass::postModLoad failed (0x%x); kernel sensors disabled\n", kr);
        return false;
    }
    gRegistered = true;
    IOLog("PongSensors: registered 6 kernel IOHIDEventService subclasses (accel/gyro/compass/als/prox/temperature)\n");
    return true;
}

extern "C" bool pong_sensor_service_start(IOService *provider, PongSensorRateCb cb, void *ctx) {
    if (gStarted) return true;
    if (!provider || !pong_sensor_service_register()) return false;
    gStarted = true;
    auto startOne = [&](auto *&slot, auto *inst, const char *name, bool ready) {
        if (inst && ready && inst->attach(provider)) {
            if (inst->start(provider)) { inst->registerService(); slot = inst; IOLog("PongSensors: kernel %s published\n", name); }
            else { inst->detach(provider); inst->release(); IOLog("PongSensors: kernel %s start failed\n", name); }
        } else {
            if (inst) inst->release();
            IOLog("PongSensors: kernel %s alloc/attach failed\n", name);
        }
    };
    auto *a = OSTypeAlloc(PongAccelService); if (a && cb) a->setRateCb(cb, ctx);
    auto *g = OSTypeAlloc(PongGyroService);  if (g && cb) g->setRateCb(cb, ctx);
    auto *m = OSTypeAlloc(PongCompassService); if (m && cb) m->setRateCb(cb, ctx);
    auto *l = OSTypeAlloc(PongAlsService);   if (l && cb) l->setRateCb(cb, ctx);
    auto *p = OSTypeAlloc(PongProximityService);
    startOne(gAccel, a, "AccelService", a && a->init());
    startOne(gGyro, g, "GyroService", g && g->init());
    startOne(gMag, m, "CompassService", m && m->init());
    startOne(gAls, l, "AlsService", l && l->init());
    startOne(gProx, p, "ProximityService", p && p->init());
    auto *t0 = OSTypeAlloc(PongTemperatureService), *t1 = OSTypeAlloc(PongTemperatureService);
    startOne(gTemperature[0], t0, "Tarc temperature", t0 && t0->initWithName("Tarc", 'Tarc'));
    startOne(gTemperature[1], t1, "NAND temperature", t1 && t1->initWithName("NAND CH0 temp", 'TN0n'));
    return gAccel || gGyro || gMag || gAls || gProx;
}

extern "C" int pong_sensor_service_submit(unsigned sensor, const uint32_t raw_bits[3], uint64_t timestamp,
                                          const uint32_t *cal_bias_bits, uint32_t axis_mask) {
    if (!raw_bits) return kIOReturnBadArgument;
    int32_t q[3], qc[3];
    switch (sensor) {
    case 0:
        if (!gAccel) return kIOReturnNotReady;
        pong_sns_convert_accel(raw_bits, axis_mask, q);
        return gAccel->deliver(q[0], q[1], q[2], timestamp);
    case 1:
        if (!gGyro) return kIOReturnNotReady;
        pong_sns_convert_gyro_deg(raw_bits, axis_mask, q);
        if (cal_bias_bits) {
            // Convert gyro bias from rad/s -> deg/s with the same axisMask (fixes 57.3x unit mismatch).
            pong_sns_convert_gyro_deg(cal_bias_bits, axis_mask, qc);
            for (int i = 0; i < 3; ++i) q[i] -= qc[i];
        }
        return gGyro->deliver(q[0], q[1], q[2], timestamp);
    case 2:
        if (!gMag) return kIOReturnNotReady;
        pong_sns_convert_mag_ut(raw_bits, axis_mask, q);
        if (cal_bias_bits) {
            pong_sns_convert_mag_ut(cal_bias_bits, axis_mask, qc);
            for (int i = 0; i < 3; ++i) q[i] -= qc[i];
        } else {
            pong_mag_bias_apply(&gMagBias, q);
        }
        return gMag->deliver(q[0], q[1], q[2], timestamp);
    case 3: {
        if (!gAls) return kIOReturnNotReady;
        /* raw_bits[0] holds IEEE float32 lux; clamp >= 1 lux when non-negative light present. */
        const int32_t luxQ16 = pong_sns_f32_to_iofixed(raw_bits[0], 1LL << 30, 30);
        uint32_t lux = luxQ16 <= 0 ? 1u : (uint32_t)((luxQ16 + 32768) >> 16);
        return gAls->deliver(lux ? lux : 1u, raw_bits[0], timestamp);
    }
    case 4:
        if (!gProx) return kIOReturnNotReady;
        return gProx->deliver(raw_bits[0] ? 1u : 0u, timestamp);
    default:
        return kIOReturnBadArgument;
    }
}

extern "C" void pong_sensor_service_counters(unsigned sensor, uint32_t *ok, uint32_t *err, int32_t *last_err) {
    *ok = 0; *err = 0; *last_err = 0;
    switch (sensor) {
    case 0: if (gAccel) gAccel->counters(ok, err, last_err); break;
    case 1: if (gGyro)  gGyro->counters(ok, err, last_err);  break;
    case 2: if (gMag)   gMag->counters(ok, err, last_err);   break;
    case 3: if (gAls)   gAls->counters(ok, err, last_err);   break;
    case 4: if (gProx)  gProx->counters(ok, err, last_err);  break;
    default: break;
    }
}
