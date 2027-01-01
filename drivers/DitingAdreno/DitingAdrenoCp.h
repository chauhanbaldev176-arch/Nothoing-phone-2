/* SPDX-License-Identifier: MIT */
#pragma once
#include "DitingAdrenoGmu.h"
#include "submit/NativeAdrenoUserClient.h"
enum : unsigned {DitingAdrenoAddressBits=33};  /* the apps' shared GPU address space */
struct DitingCpOps {
    NativeAdrenoRingIo registers;
    ArmSmmu4KIo smmu;
    void (*record)(const char *,unsigned,uint64_t,uint64_t);
};
struct DitingCpBackend {
    NativeAdrenoVm *vm;
    NativeAdrenoSubmit *submit;
    NativeAdrenoRing *ring;
    NativeAdrenoTimer *timer;
    NativeAdrenoStatus *status;
    NativeAdrenoRingClock clock;
    NativeAdrenoAbiDeviceInfo info;
    unsigned output_bits;
    bool (*healthy)();
};
/* prepare is called while GX and the CM3 are still stopped; nothing published.
 * start requires the actual GMU power ACK, GX OOB and START ACK. */
IOReturn DitingAdrenoCpPrepare(const DitingCpOps *);
IOReturn DitingAdrenoCpStart(DitingGpuGmuDevice *);
/* Refuse all new GPU work until a restart. Work already on the ring finishes; its buffers stay retained. */
void DitingAdrenoCpStop();
bool DitingAdrenoPublishClient(DitingCpBackend *);
