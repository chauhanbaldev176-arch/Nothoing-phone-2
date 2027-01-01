// SPDX-License-Identifier: BSD-2-Clause-Patent
// One HID device per motion sensor, and one for the orientation, decoded by iOS's own HID event driver. Included by NativeHidInput27.cpp,
// whose object is the one the build binds to the kernelcache's IOHIDDevice.
#include "PongSensorHid.h"

class PongMotionHid : public IOHIDDevice {
    OSDeclareDefaultStructors(PongMotionHid)
    IOWorkLoop *loop = nullptr;
    unsigned sensor = 0;

    static IOReturn submitAction(OSObject *owner, void *bytes, void *length, void *, void *) {
        PongMotionHid *self = OSDynamicCast(PongMotionHid, owner);
        IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::withBytes(bytes, vm_size_t(uintptr_t(length)), kIODirectionNone);
        const IOReturn result = self && buffer ? self->handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(buffer);
        return result;
    }

public:
    void setSensor(unsigned kind) { sensor = kind; }
    IOReturn submit(uint8_t *report, uint32_t length) {
        return loop ? loop->runAction(&PongMotionHid::submitAction, this, report, reinterpret_cast<void *>(uintptr_t(length))) : kIOReturnNotReady;
    }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("SPU"); }
    OSString *newProductString() const override {
        static const char *const names[] = {"Pong accelerometer", "Pong gyroscope", "Pong compass", "Pong light", "Pong proximity", "Pong orientation"};
        return OSString::withCString(names[sensor]);
    }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        uint32_t bytes = 0;
        const uint8_t *data = pong_hid_descriptor(sensor, &bytes);
        if (!out || !data) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(data, bytes, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop = IOWorkLoop::workLoop();
        // Without HIDDefaultBehavior no event driver takes a sensor.
        return loop && setProperty("Built-In", true) && setProperty("HIDDefaultBehavior", true) && IOHIDDevice::start(provider);
    }
    // Overridden only so that the vtable holds no IOHIDDevice method the build's binder has no slot for.
    void stop(IOService *provider) override { IOHIDDevice::stop(provider); }
    void free() override {
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(PongMotionHid, IOHIDDevice)

// Attaches beside the input device, whose probe has registered this file's classes by then.
extern "C" IOService *pong_motion_hid_start(unsigned sensor, IOService *provider) {
    PongMotionHid *device = new PongMotionHid;
    if (!device) return nullptr;
    device->setSensor(sensor);
    if (device->init() && device->attach(provider)) {
        if (device->start(provider)) return device;
        device->detach(provider);
    }
    device->release();
    return nullptr;
}
extern "C" int pong_motion_hid_submit(IOService *device, uint8_t *report, uint32_t length) {
    return static_cast<PongMotionHid *>(device)->submit(report, length);
}
