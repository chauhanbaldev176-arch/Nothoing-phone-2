// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * "Speaker" for iOS 27: CoreAudio opens it, sets its volume and plays into a ring. The device itself is DitingPower's
 * IOAudio2 adapter; its hardware calls end in DitingPower/DitingAudio.cpp, which plays the ring through the audio DSP and
 * the two amplifiers, or answers as if it did when that is off or failed.
 *
 * pong_audio=1: silent, no hardware is touched. pong_audio=2: also "Hawking", the always-silent input that iOS's
 * VirtualAudio wanted beside the speaker before it would build the speaker route (hakios-xnu-kernel
 * components/audio/audio_plugin.c). pong_audio=3: the real speaker, limited in level (PongTfa.h), without an input.
 * pong_audio=7: the speaker, a silent "Hawking", "HPMic" (the bottom microphone, PongMic.h, on only while iOS records) and
 * "Receiver": with it iOS offers the loudspeaker button in calls. The last two follow breezeczz/NativeIOA2Audio b96ef3d.
 * pong_audio=7 with pong_cell_voice=1: also the sound of calls (PongVoice.h), from the modem driver's notices.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "DitingAudioAbi.h"
#include "../PongModem/sdx70/include/QcomSdx70Baseband.h"

namespace {
IOBufferMemoryDescriptor *gControl;
const OSMetaClass *gParent;
}
extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void __GLOBAL__sub_I_PongAudio27_cpp(void) __asm__("__GLOBAL__sub_I_PongAudio27.cpp");
int sheng_audio_request(uint32_t);
void pong_speaker_start(unsigned mode);
void pong_voice_enable(bool (*active)(uint64_t, bool));
void pong_voice_request(uint64_t call, unsigned vsid, bool granted);
IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t) {gControl->retain(); return gControl;}
}

// Apple's own IOAudio2Device is in this kernel, so ours needs another name. CoreAudio matches by class, so the metaclass
// names Apple's as its parent; the object is a plain IOService and must never reach Apple's IOAudio2 code.
#define IOAudio2Device PongAudio2Device
#define IOAudio2DeviceUserClient PongAudio2DeviceUserClient
#define DITING_AUDIO2_OWN_METACLASS 1
#include "DitingIOAudio2.h"
OSDefineMetaClassWithInit(PongAudio2Device, IOService, )
PongAudio2Device::MetaClass::MetaClass() : OSMetaClass("PongAudio2Device", gParent, sizeof(PongAudio2Device)) {}
OSDefineDefaultStructors(PongAudio2Device, IOService)

// These run on the modem's thread under its lock. An own ringing tone (on_local_ringback) is not played.
static void enableCalls() {
    unsigned voice = 0;
    if (!PE_parse_boot_argn("pong_cell_voice", &voice, sizeof(voice)) || voice != 1) return;
    pong_voice_enable([](uint64_t call, bool granted) {return granted ? qcom_sdx70_voice_native_active(call) : qcom_sdx70_voice_early_active(call);});
    struct qcom_sdx70_voice_callbacks calls = {};
    calls.on_early_media = [](void *, uint64_t call, unsigned, uint32_t vsid, bool active) {pong_voice_request(active ? call : 0, vsid, false);};
    calls.on_call_grant = [](void *, uint64_t call, unsigned, uint32_t vsid) {pong_voice_request(call, vsid, true);};
    calls.on_call_end = [](void *) {pong_voice_request(0, 0, true);};
    qcom_sdx70_set_voice_callbacks(&calls);
}

extern "C" void pong_audio_start(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("pong_audio", &mode, sizeof(mode)) || !mode) return;
    OSReturn status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    const OSSymbol *name = OSSymbol::withCString("IOAudio2Device");
    gParent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    gControl = IOBufferMemoryDescriptor::withCapacity(sizeof(ShengAudioControl), kIODirectionInOut);
    if (status != kOSReturnSuccess || !gParent || !gControl) {
        IOLog("PongAudio: no sound device: IOAudio2Family status %x, class %d, memory %d\n", status, gParent != nullptr, gControl != nullptr);
        return;
    }
    bzero(gControl->getBytesNoCopy(), sizeof(ShengAudioControl));
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("PongAudio: no sound device: preModLoad failed\n");
        return;
    }
    __GLOBAL__sub_I_PongAudio27_cpp();
    status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess) {
        IOLog("PongAudio: no sound device: classes refused, %x\n", status);
        return;
    }
    IOService *platform = IOService::getPlatform();
    if (!diting_audio2_publish(platform) || (mode == 2 && !diting_audio2_publish(platform, IOAudio2Device::Hawking)) ||
        (mode == 7 && (!diting_audio2_publish(platform, IOAudio2Device::Microphone) || !diting_audio2_publish(platform, IOAudio2Device::Receiver) ||
                       !diting_audio2_publish(platform, IOAudio2Device::Actuator) || !diting_audio2_publish(platform, IOAudio2Device::Baseband) ||
                       !pong_haptics_ready(platform))))
        IOLog("PongAudio: a sound device failed to start\n");
    else {
        if (mode == 7) enableCalls();
        pong_speaker_start(mode);
    }
}
