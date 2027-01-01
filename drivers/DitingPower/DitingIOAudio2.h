/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Native output-only IOAudio2 adapter. Architecture reference: data-a-live's
 * documented PandoraAudio contract; selectors, control dictionaries and
 * status mapping were checked against Diting's 22H374 CoreAudio. No Apple
 * IOAudio2Family is prelinked in this board profile. No real capture endpoint.
 * iOS 27 does join Apple's family: drivers/PongAudio renames both classes and
 * defines their metaclasses itself, and sets DITING_AUDIO2_OWN_METACLASS.
 */
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <IOKit/IOMessage.h>
#include "../PongHaptic/PongActuator.h"
#include "../PongHaptic/PongHaptic.h"
extern "C" bool diting_audio_start_ready(void);
extern "C" void pong_mic_request(bool on);  // the microphone's StartIO / StopIO; returns when recording, or silent
extern "C" bool pong_voice_loud(int want);  // in a call: 1 loudspeaker, 0 earpiece, -1 the other one
extern "C" void pong_voice_mute(int on);    // in a call: 1 mute mic, 0 unmute mic
extern "C" void pong_voice_volume(unsigned gain_q16);  // in a call: 0..65536 downlink volume scale
extern "C" bool diting_audio_real(void);  // false: nothing reads the ring, so StopIO has no tail to wait for

namespace {
// Native HAL input is signed packed S16. Convert explicitly to the Q31
// physical ring; do not rely on an inferred 24-in-32 client alignment.
constexpr unsigned Audio2Frames=16384,Audio2Rate=48000,Audio2FrameBytes=4,Audio2SampleBytes=2;
// True perceptual 3 dB/step logarithmic curve (-45 dB at step 1 -> 0 dB at step 16; true mute at step 0).
// Paired with vol-scaled limiter ceiling in PongTfa.h so low steps stay genuinely quiet and high steps get full loudness.
constexpr unsigned Audio2Gain[]={0,368,520,735,1039,1468,2074,2931,4142,5853,8271,11687,16514,23336,32975,46597,65536};
// Dedicated voice-call volume scale: loud & clear across normal-to-max steps (full +9 dB on loudspeaker at steps 12-16).
constexpr unsigned VoiceVolQ16[]={16384,16384,20000,24000,28000,32768,37000,41000,45000,49000,53000,57000,65536,65536,65536,65536,65536};
constexpr int64_t Audio2Db[]={-412316860416LL,-193273528320LL,-180388626432LL,-167503724544LL,-154618822656LL,-141733920768LL,-128849018880LL,-115964116992LL,-103079215104LL,-90194313216LL,-77309411328LL,-64424509440LL,-51539607552LL,-38654705664LL,-25769803776LL,-12884901888LL,0LL};
struct Audio2Status {volatile uint64_t frames,host,seed;volatile uint64_t clientInputEnd,clientOutputEnd;};
struct Audio2Transition {
 IOLock *lock;
 explicit Audio2Transition(IOLock *value):lock(value){IOLockLock(lock);}
 ~Audio2Transition(){IOLockUnlock(lock);}
};
void audio2num(OSDictionary *d,const char *key,uint64_t value,unsigned bits=32) {
 auto n=OSNumber::withNumber(value,bits);if(n){d->setObject(key,n);n->release();}
}
OSDictionary *audio2format(bool range,unsigned channels,uint32_t rate=Audio2Rate) {
 auto d=OSDictionary::withCapacity(11);if(!d)return nullptr;
 if(range){audio2num(d,"min sample rate",uint64_t(rate)<<32,64);audio2num(d,"max sample rate",uint64_t(rate)<<32,64);}
 else audio2num(d,"sample rate",uint64_t(rate)<<32,64);
 audio2num(d,"format ID",'lpcm');audio2num(d,"format flags",12);
 audio2num(d,"bytes per packet",channels*Audio2SampleBytes);audio2num(d,"frames per packet",1);
 audio2num(d,"bytes per frame",channels*Audio2SampleBytes);audio2num(d,"channels per frame",channels);audio2num(d,"bits per channel",16);return d;
}
}

class IOAudio2Device : public IOService {
 OSDeclareDefaultStructors(IOAudio2Device)
public:
 IOBufferMemoryDescriptor *status=nullptr,*ring=nullptr;
 IOLock *gate=nullptr,*controlGate=nullptr,*ioGate=nullptr;
 bool running=false,clockRunning=false,starting=false,streamEnabled=true,draining=false;unsigned users=0;
 uint64_t origin=0,seed=0,readAt=0,drainEnd=0;bool readValid=false,pcmReported=false;
 unsigned gain=Audio2Gain[13],volume=13,muted=0,source='imic';
 enum Kind:unsigned {Speaker,Hawking,Microphone,Receiver,Actuator,Baseband} kind=Speaker;
 bool companion=false;  // not on the speakers' playback graph: Hawking (always silent; iOS wants it beside the speaker), the microphone, the vibration motor
 bool input() const {return kind==Hawking||kind==Microphone;}
 void vibrate();PongActuator motion={};
 uint64_t writeAt=0;bool writeValid=false;
 void capture(const volatile int16_t *,unsigned);
 // shortcut: outside calls the receiver's sound plays on both speakers; give start() its own amplifier when apps' calls matter
 unsigned channels() const {return kind==Speaker?2:1;}
 unsigned rate=Audio2Rate;  // a call's line: 16000 or 8000, as iOS asks
 bool setRate(unsigned);bool lineStreams();
 bool start(IOService *) override;
 void free() override;
 IOReturn setProperties(OSObject *) override;
 IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **) override;
 IOReturn startOutput(bool retained=false);IOReturn resumeOutput();void stopOutput();void clockLoop();
 void controls();void port(const char *);IOReturn control(unsigned,unsigned,uint64_t *);
 IOReturn setStreamActive(bool);
 bool fill(int32_t *,unsigned);
};
#ifndef DITING_AUDIO2_OWN_METACLASS
OSDefineMetaClassAndStructors(IOAudio2Device,IOService)
#endif
// iOS's haptic server starts only once a service of this name exists ("firmware is ready"). Without it SpringBoard's main thread waited
// 1 s for every vibration, 30 times in calls-104. Its presence is all that is looked at. After NamiOS NamiAudio2.cpp (MIT).
class AHSFirmwareReadyNotifier : public IOService {
 OSDeclareDefaultStructors(AHSFirmwareReadyNotifier)
};
OSDefineMetaClassAndStructors(AHSFirmwareReadyNotifier,IOService)
static bool pong_haptics_ready(IOService *provider) {
 auto n=OSTypeAlloc(AHSFirmwareReadyNotifier);if(!n)return false;
 if(!n->init()||!n->attach(provider)){n->release();return false;}
 n->setName("AHSFirmwareReadyNotifier");n->registerService();return true;
}
static IOAudio2Device *ditingAudio2,*pongAudio2Input,*pongAudio2Receiver;
// Speaker and receiver share the one playback graph: it runs while either runs, and plays the one iOS started last.
static IOLock *audio2OutputGate;static unsigned audio2Outputs;static IOAudio2Device *audio2Latest;
static int audio2output(IOAudio2Device *d,bool on) {
 IOLockLock(audio2OutputGate);int r=0;
 if(on){audio2Latest=d;if(!audio2Outputs++)r=sheng_audio_request(0);if(r)audio2Outputs--;}
 else if(!--audio2Outputs)r=sheng_audio_request(1);
 IOLockUnlock(audio2OutputGate);return r;
}

// What CoreAudio's IOAudio2DeviceNotificationPortMessageHandler reads (27.2.1): a count, then 32 bytes each. After NamiOS NamiAudio2.cpp (MIT).
struct Audio2Notice {uint32_t object,type;uint64_t data[3];};
struct Audio2NoticeMessage {mach_msg_header_t head;uint32_t pad,count;Audio2Notice notice;};
static_assert(sizeof(Audio2Notice)==32&&sizeof(Audio2NoticeMessage)==sizeof(mach_msg_header_t)+40,"the message CoreAudio reads");
class IOAudio2DeviceUserClient : public IOUserClient {
 OSDeclareDefaultStructors(IOAudio2DeviceUserClient)
 IOLock *portGate=nullptr;mach_port_t port=MACH_PORT_NULL;
 // iOS waits 2 s for these answers: 'cval' = a control has this value, 'conf' = pause the sound, call performConfigChange, read again
 void notice(uint32_t object,uint32_t type,uint64_t value) {
  Audio2NoticeMessage m={};m.count=1;m.notice.object=object;m.notice.type=type;m.notice.data[0]=value;
  IOLockLock(portGate);kern_return_t r=KERN_INVALID_NAME;
  if(port!=MACH_PORT_NULL) {
   m.head.msgh_bits=MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND,0);m.head.msgh_size=sizeof(m);m.head.msgh_remote_port=port;
   r=mach_msg_send_from_kernel_with_options(&m.head,sizeof(m),MACH64_SEND_TIMEOUT,MACH_MSG_TIMEOUT_NONE);
  }
  IOLockUnlock(portGate);IOLog("PongAudio: client=%u told iOS %c%c%c%c %u result=%x\n",clientId,type>>24,type>>16&255,type>>8&255,type&255,unsigned(value),r);
 }
 IOAudio2Device *audio=nullptr;bool active=false;IOLock *requestGate=nullptr;unsigned clientId=0;
public:
 bool start(IOService *p) override {
  auto d=OSDynamicCast(IOAudio2Device,p);if(!d||!IOUserClient::start(p))return false;
  requestGate=IOLockAlloc();portGate=IOLockAlloc();if(!requestGate||!portGate)return false;
  static unsigned nextId=0;clientId=__atomic_add_fetch(&nextId,1,__ATOMIC_RELAXED);
  d->retain();audio=d;return true;
 }
 void stopClient() {
  if(!requestGate)return;
  Audio2Transition transition(requestGate);
  if(__atomic_exchange_n(&active,false,__ATOMIC_ACQ_REL)){audio->stopOutput();IOLog("PongAudio: client=%u close/stop ownership released\n",clientId);}
 }
 void free() override {if(audio){stopClient();audio->release();audio=nullptr;}if(port!=MACH_PORT_NULL)releaseNotificationPort(port);if(portGate)IOLockFree(portGate);if(requestGate)IOLockFree(requestGate);IOUserClient::free();}
 IOReturn clientClose() override {stopClient();terminate();return kIOReturnSuccess;}
 IOReturn setProperties(OSObject *p) override {return audio?audio->setProperties(p):kIOReturnNotReady;}
 IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
  if(!audio||!options||!memory)return kIOReturnBadArgument;
  auto m=type==0?audio->status:(type==1||type==0x10000001||type==0x10000002)?audio->ring:nullptr;
  if(!m)return kIOReturnUnsupported;
  // 22H374 HALS_IOA2Engine2::_FirstIOThreadStarted writes the
  // client position/host at status+0x18/+0x20. This is a shared
  // bidirectional ABI, not a read-only zero-timestamp page. The
  // dedicated allocation contains no kernel pointers or adjacent data.
  m->retain();*options=0;*memory=m;return kIOReturnSuccess;
 }
 IOReturn registerNotificationPort(mach_port_t p,UInt32 type,io_user_reference_t) override {
  if(type)return kIOReturnUnsupported;
  IOLockLock(portGate);if(port!=MACH_PORT_NULL)releaseNotificationPort(port);port=p;IOLockUnlock(portGate);return kIOReturnSuccess;
 }
 IOReturn externalMethod(uint32_t s,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) override;
 IOExternalTrap *getTargetAndTrapForIndex(IOService **target,UInt32 index) override {
  static IOExternalTrap trap={nullptr,static_cast<IOTrap>(&IOAudio2DeviceUserClient::doIO)};
  if(index||!target)return nullptr;*target=this;return &trap;
 }
 IOReturn doIO(void *,void *,void *,void *,void *,void *) {
  // Native built-in-style output exchanges samples through its mapped ring,
  // with no asynchronous block-control command. Publish CPU stores before
  // the physical worker reads them; never claim a completed DSP buffer here.
  __asm__ volatile("dmb ish":::"memory");return __atomic_load_n(&active,__ATOMIC_ACQUIRE)?kIOReturnSuccess:kIOReturnNotReady;
 }
};
OSDefineMetaClassAndStructors(IOAudio2DeviceUserClient,IOUserClient)

void IOAudio2Device::controls() {
 auto list=OSArray::withCapacity(2);if(!list)return;
 if(kind==Baseband) {  // VirtualAudio Device_Baseband_Voice_Aspen requires clock source 'bb2w'
  auto d=OSDictionary::withCapacity(9);auto sources=OSArray::withCapacity(1);auto s=OSDictionary::withCapacity(2);
  if(d&&sources&&s) {
   audio2num(s,"value",'bb2w');if(auto n=OSString::withCString("Baseband")){s->setObject("name",n);n->release();}
   sources->setObject(s);
   audio2num(d,"control ID",1);audio2num(d,"base class",'slct');audio2num(d,"class",'csrc');audio2num(d,"scope",'glob');audio2num(d,"element",0);
   d->setObject("read only",kOSBooleanFalse);d->setObject("multi-selector",kOSBooleanFalse);audio2num(d,"value",'bb2w');d->setObject("selectors",sources);
   list->setObject(d);
  }
  OSSafeReleaseNULL(s);OSSafeReleaseNULL(d);OSSafeReleaseNULL(sources);
 }
 if(kind==Microphone) {  // VirtualAudio takes a microphone only with its data sources (NativeIOA2Audio b96ef3d, BSD-2-Clause-Patent)
  auto d=OSDictionary::withCapacity(8);auto sources=OSArray::withCapacity(2);
  for(unsigned i=0;d&&sources&&i<2;i++)if(auto s=OSDictionary::withCapacity(2)) {
   audio2num(s,"value",i?'smic':'imic');if(auto n=OSString::withCString(i?"Front":"Bottom")){s->setObject("name",n);n->release();}
   sources->setObject(s);s->release();
  }
  if(d&&sources) {
   audio2num(d,"control ID",2);audio2num(d,"base class",'slct');audio2num(d,"class",'dsrc');audio2num(d,"scope",'inpt');audio2num(d,"element",0);
   d->setObject("read only",kOSBooleanFalse);audio2num(d,"value",source);d->setObject("selectors",sources);list->setObject(d);
  }
  OSSafeReleaseNULL(d);OSSafeReleaseNULL(sources);
 }
 // NativeIOA2Audio parity: both Speaker and Receiver expose ONLY volume (id=1), no output mute.
 for(unsigned id=1;id<=(kind==Speaker||kind==Receiver?1u:0u);id++) {
  auto d=OSDictionary::withCapacity(10);if(!d)continue;
  audio2num(d,"control ID",id);audio2num(d,"class",id==1?'vlme':'mute');
  audio2num(d,"base class",id==1?'levl':'togl');audio2num(d,"scope",'outp');
  audio2num(d,"element",0);audio2num(d,"value",id==1?volume:muted);
  d->setObject("read only",kOSBooleanFalse);
  if(id==1) {
   auto ranges=OSArray::withCapacity(16);
   if(ranges) {
    for(unsigned i=0;i<16;i++) {
     auto range=OSDictionary::withCapacity(4);if(!range)continue;
     audio2num(range,"start int value",i);audio2num(range,"start db value",uint64_t(Audio2Db[i]),64);
     audio2num(range,"integer steps",1);audio2num(range,"db per step",uint64_t(Audio2Db[i+1]-Audio2Db[i]),64);
     ranges->setObject(range);range->release();
    }
    d->setObject("range map",ranges);audio2num(d,"transfer function",0);ranges->release();
   }
  }
  list->setObject(d);d->release();
 }
 setProperty("controls",list);list->release();
}
// iOS 27's VirtualAudio sorts built-in endpoints by their port type ('pspk'/'prec'/'pmbi'/'pact').
void IOAudio2Device::port(const char *uid) {
 const uint32_t type=kind==Speaker?'pspk':kind==Receiver?'prec':kind==Actuator?'pact':'pmbi';
 auto data=OSData::withBytes(&type,sizeof(type));auto d=OSDictionary::withCapacity(7);auto list=OSArray::withCapacity(1);
 if(data&&d&&list) {
  audio2num(d,"property selector",'ptyp');audio2num(d,"property scope",'glob');audio2num(d,"property data type",'raww');audio2num(d,"property qualifier data type",0);
  if(auto key=OSString::withCString("ptyp")){d->setObject("registry key",key);key->release();}
  d->setObject("property is invariant",kOSBooleanTrue);d->setObject("property is settable",kOSBooleanFalse);
  list->setObject(d);setProperty("ptyp",data);setProperty("custom property info",list);
 }
 OSSafeReleaseNULL(data);OSSafeReleaseNULL(d);OSSafeReleaseNULL(list);
 setProperty("model UID",uid);setProperty("allows auto route",kOSBooleanTrue);
}
bool IOAudio2Device::lineStreams() {
 auto current=audio2format(false,1,rate),wide=audio2format(true,1,16000),narrow=audio2format(true,1,8000);
 auto formats=OSArray::withCapacity(2);bool ok=current&&wide&&narrow&&formats;
 if(ok){formats->setObject(narrow);formats->setObject(wide);}
 for(unsigned id=1;ok&&id<=2;id++) {
  auto stream=OSDictionary::withCapacity(7);auto list=OSArray::withCapacity(1);ok=stream&&list;
  if(ok) {
   audio2num(stream,"stream ID",id);audio2num(stream,"starting channel",1);audio2num(stream,"terminal type",id==1?'micr':'spkr');
   audio2num(stream,"buffer mapping options",1);
   stream->setObject("current format",current);stream->setObject("available formats",formats);list->setObject(stream);
   setProperty(id==1?"input streams":"output streams",list);
  }
  OSSafeReleaseNULL(stream);OSSafeReleaseNULL(list);
 }
 if(ok)setProperty("sample rate",uint64_t(rate)<<32,64);
 OSSafeReleaseNULL(current);OSSafeReleaseNULL(wide);OSSafeReleaseNULL(narrow);OSSafeReleaseNULL(formats);return ok;
}
bool IOAudio2Device::setRate(unsigned hz) {
 if(kind!=Baseband||(hz!=8000&&hz!=16000))return false;
 IOLockLock(controlGate);rate=hz;const bool ok=lineStreams();IOLockUnlock(controlGate);return ok;
}
bool IOAudio2Device::start(IOService *p) {
 if(!IOService::start(p))return false;
 gate=IOLockAlloc();controlGate=IOLockAlloc();ioGate=IOLockAlloc();
 const auto opts=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared);
 status=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,opts,4096,4096);
 ring=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,opts,Audio2Frames*Audio2FrameBytes,4096);
 const bool isBaseband=kind==Baseband;
 if(isBaseband)rate=16000;
 auto stream=OSDictionary::withCapacity(7);auto current=audio2format(false,channels(),rate);auto available=audio2format(true,channels(),rate);
 auto formats=OSArray::withCapacity(2);auto outputs=OSArray::withCapacity(1);auto inputs=OSArray::withCapacity(1);
 bool ok=gate&&controlGate&&ioGate&&status&&ring&&stream&&current&&available&&formats&&outputs&&inputs;
 if(ok){
  bzero(status->getBytesNoCopy(),4096);bzero(ring->getBytesNoCopy(),Audio2Frames*Audio2FrameBytes);
  if(isBaseband) {
   ok=lineStreams();
   setName("Baseband Voice");
   setProperty("device UID","Baseband Voice");setProperty("device name","Baseband Voice");setProperty("model UID","Baseband Voice");
   setProperty("allows auto route",kOSBooleanTrue);setProperty("device manufacturer","Apple");
   setProperty("transport type",uint64_t('bltn'),32);
   setProperty("io buffer frame size",uint64_t(1024u),32);setProperty("clock domain",uint64_t(1u),32);
   setProperty("exclusive access owner",uint64_t(uint32_t(-1)),32);
   setProperty("NativeSandboxGrantProcess","audiomxd,mediaserverd");controls();
  } else {
   audio2num(stream,"stream ID",1);audio2num(stream,"starting channel",1);audio2num(stream,"terminal type",input()?'micr':kind==Receiver?'rcvr':'spkr');
   audio2num(stream,"buffer mapping options",1);  // kIOMapAnywhere (required by HALB_UCObject::MapMemory)
   formats->setObject(available);stream->setObject("current format",current);stream->setObject("available formats",formats);(input()?inputs:outputs)->setObject(stream);
   static const char *const uids[]={"Speaker","Hawking","HPMic","Receiver","Actuator","Baseband Voice"};
   const char *name=uids[kind];setProperty("device UID",name);setProperty("device name",kind==Microphone?"Microphone":name);
   if(kind!=Hawking)port(name);
   setProperty("device manufacturer","Apple");
   setProperty("transport type",uint64_t('bltn'),32);setProperty("sample rate",uint64_t(Audio2Rate)<<32,64);
   setProperty("io buffer frame size",uint64_t(Audio2Frames),32);setProperty("clock domain",uint64_t(1u),32);
   setProperty("exclusive access owner",uint64_t(uint32_t(-1)),32);
   setProperty("output latency",uint64_t(480),32);setProperty("output safety offset",uint64_t(960),32);
   setProperty("input latency",uint64_t(input()?480:0),32);setProperty("input safety offset",uint64_t(input()?1440:0),32);
   setProperty(input()?"input streams":"output streams",input()?inputs:outputs);
   setProperty("NativeSandboxGrantProcess","audiomxd,mediaserverd");if(kind!=Hawking)controls();
  }
 }
 OSSafeReleaseNULL(stream);OSSafeReleaseNULL(current);OSSafeReleaseNULL(available);
 OSSafeReleaseNULL(formats);OSSafeReleaseNULL(outputs);OSSafeReleaseNULL(inputs);return ok;
}
void IOAudio2Device::free() {
 OSSafeReleaseNULL(status);OSSafeReleaseNULL(ring);if(gate)IOLockFree(gate);if(controlGate)IOLockFree(controlGate);if(ioGate)IOLockFree(ioGate);IOService::free();
}
IOReturn IOAudio2Device::setProperties(OSObject *p) {
 auto d=OSDynamicCast(OSDictionary,p);if(!d)return kIOReturnBadArgument;
 if(auto owner=OSDynamicCast(OSNumber,d->getObject("exclusive access owner")))setProperty("exclusive access owner",owner);
 return kIOReturnSuccess;
}
IOReturn IOAudio2Device::newUserClient(task_t t,void *s,UInt32 type,OSDictionary *props,IOUserClient **out) {
 if(type||!out)return kIOReturnBadArgument;
 auto c=OSTypeAlloc(IOAudio2DeviceUserClient);if(!c)return kIOReturnNoMemory;
 if(!c->initWithTask(t,s,type,props)||!c->attach(this)||!c->start(this)){c->detach(this);c->release();return kIOReturnError;}
 *out=c;IOLog("PongAudio: native CoreAudio client opened\n");return kIOReturnSuccess;
}
static void audio2clock(void *p,wait_result_t) {
 static_cast<IOAudio2Device *>(p)->clockLoop();thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);
}
IOReturn IOAudio2Device::startOutput(bool retained) {
 // Serialize start/stop requests without blocking PCM or volume controls.
 // A rapid stop/start (lock/wake or ringtone preview) must wait for the old
 // clock to retire, rather than leave CoreAudio with a transient Busy error.
 Audio2Transition transition(ioGate);
 IOLockLock(gate);
 if(running){
  // A fresh HAL client can join the engine retained by another client
  // after display sleep. It must activate the shared output stream too.
  if(!streamEnabled){streamEnabled=true;readValid=false;pcmReported=false;}
  if(!retained)users++;IOLockUnlock(gate);if(!companion)pong_voice_loud(kind==Speaker);return kIOReturnSuccess;
 }
 uint64_t until=0;clock_interval_to_deadline(100,kMillisecondScale,&until);
 while(clockRunning) {
  if(IOLockSleepDeadline(gate,&clockRunning,until,THREAD_UNINT)!=THREAD_AWAKENED && clockRunning) {
   IOLockUnlock(gate);return kIOReturnTimeout;
  }
 }
 if(starting){IOLockUnlock(gate);return kIOReturnBusy;}
 starting=true;IOLockUnlock(gate);
 // Starting the physical DSP graph may take seconds. Neither PCM fill nor
 // a system volume/mute request may wait behind that hardware transition.
 if(companion){if(kind==Microphone)pong_mic_request(true);}
 else if(pong_voice_loud(kind==Speaker);audio2output(this,true)){IOLockLock(gate);starting=false;IOLockUnlock(gate);return kIOReturnNotReady;}
 auto shared=sheng_audio_memory(0);auto c=shared?static_cast<ShengAudioControl *>(shared->getBytesNoCopy()):nullptr;
 // The hardware worker owns APM and amp transitions. Start the native clock
 // only after that real transition, not immediately on a queued request.
 for(unsigned i=0;!companion&&c&&i<500&&!diting_audio_start_ready()&&!(c->state&ShengAudioOutputStartFailed)&&(c->state&ShengAudioOutputReady);i++)IOSleep(10);
 bool ready=companion||(c&&diting_audio_start_ready());OSSafeReleaseNULL(shared);
 if(!ready){audio2output(this,false);IOLockLock(gate);starting=false;IOLockUnlock(gate);return kIOReturnNotReady;}
 IOLockLock(gate);starting=false;
 bzero(ring->getBytesNoCopy(),Audio2Frames*Audio2FrameBytes);origin=mach_absolute_time();seed++;readAt=0;readValid=true;pcmReported=false;streamEnabled=true;writeValid=false;
 auto st=static_cast<Audio2Status *>(status->getBytesNoCopy());st->host=origin;st->frames=0;
 // Start returns before CoreAudio's IO thread writes these positions. A
 // previous session's output end must not be interpreted as fresh samples.
 __atomic_store_n(&st->clientInputEnd,0,__ATOMIC_RELEASE);
 __atomic_store_n(&st->clientOutputEnd,0,__ATOMIC_RELEASE);
 __atomic_store_n(&st->seed,seed,__ATOMIC_RELEASE);
 running=clockRunning=true;users=1;retain();thread_t t=nullptr;
 auto r=kernel_thread_start(audio2clock,this,&t);
 if(r!=KERN_SUCCESS){running=clockRunning=false;users=0;release();if(kind==Microphone)pong_mic_request(false);else if(!companion)audio2output(this,false);}
 else thread_deallocate(t);
 IOLockUnlock(gate);IOLog("PongAudio: native output start kind=%u result=%x\n",unsigned(kind),r);return r==KERN_SUCCESS?kIOReturnSuccess:kIOReturnNoResources;
}
void IOAudio2Device::stopOutput() {
 Audio2Transition transition(ioGate);
 IOLockLock(gate);
 if(!users || --users){const unsigned remaining=users;IOLockUnlock(gate);IOLog("PongAudio: native StopIO remaining_users=%u\n",remaining);return;}
 auto st=static_cast<Audio2Status *>(status->getBytesNoCopy());
 drainEnd=__atomic_load_n(&st->clientOutputEnd,__ATOMIC_ACQUIRE);
 draining=!companion && audio2Latest==this && diting_audio_real() && running && readValid && drainEnd>readAt;
 const uint64_t pending=draining?(drainEnd-readAt<Audio2Frames?drainEnd-readAt:Audio2Frames):0;
 IOLockUnlock(gate);
 // A short lock sound can stop while its last HAL period is still ahead of
 // the physical reader. The old code stopped that reader immediately; the
 // later DSP drain could only drain silence. Hold ownership of the mapped
 // ring and consume only the frozen committed tail before StopIO returns.
 // No PCM gate is held while the real DSP worker progresses; a new start is
 // ordered by ioGate. At most one 341ms ring plus a bounded scheduling margin.
 if(pending){
  uint64_t deadline=0;clock_interval_to_deadline(400,kMillisecondScale,&deadline);
  while(mach_absolute_time()<deadline){
   IOLockLock(gate);const bool done=!running || readAt>=drainEnd;IOLockUnlock(gate);
   if(done)break;IOSleep(5);
  }
 }
 IOLockLock(gate);const uint64_t left=draining && drainEnd>readAt?drainEnd-readAt:0;
 draining=false;running=false;if(kind==Microphone)pong_mic_request(false);else if(!companion)audio2output(this,false);IOLockUnlock(gate);
 IOLog("PongAudio: native StopIO kind=%u remaining_users=0 committed_tail=%llu unconsumed=%llu\n",unsigned(kind),pending,left);
}
IOReturn IOAudio2Device::resumeOutput() {
 // Lock-sound StopIO and a retained client's wake StartIO must use the same
 // transition lock. Checking running outside it can report success just
 // before another client stops the last physical engine. A retained client
 // reactivates its stream without adding another ownership reference.
 return startOutput(true);
}
void IOAudio2Device::clockLoop() {
 for(;;){IOSleep(10);IOLockLock(gate);if(!running){clockRunning=false;IOLockWakeup(gate,&clockRunning,false);if(motion.buzz)pong_haptic_play(0,0);motion={};IOLockUnlock(gate);break;}
  if(kind==Actuator)vibrate();
  uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-origin,&ns);
  uint64_t frames=(ns/1000000000*48000+(ns%1000000000)*48000/1000000000)/Audio2Frames*Audio2Frames,ticks=0;
  nanoseconds_to_absolutetime(frames*62500/3,&ticks);
  auto st=static_cast<Audio2Status *>(status->getBytesNoCopy());st->frames=frames;st->host=origin+ticks;
  __atomic_store_n(&st->seed,seed,__ATOMIC_RELEASE);IOLockUnlock(gate);
 }release();
}
IOReturn IOAudio2Device::control(unsigned id,unsigned value,uint64_t *result) {
 if(kind==Baseband){
  if(id!=1||value!='bb2w')return kIOReturnBadArgument;
  if(result)*result=value;return kIOReturnSuccess;
 }
 if(kind==Microphone){  // one microphone answers for both sources + input mute
  if(id==3 && value<=1) {
   IOLockLock(controlGate);
   IOLockLock(gate);muted=value;if(result)*result=value;IOLockUnlock(gate);
   controls();IOLockUnlock(controlGate);
   pong_voice_mute(value!=0);
   IOLog("PongAudio: native mic mute=%u\n",value);
   messageClients(kIOMessageServicePropertyChange);return kIOReturnSuccess;
  }
  if(id!=2||(value!='imic'&&value!='smic'))return kIOReturnBadArgument;
  IOLockLock(controlGate);source=value;if(result)*result=value;controls();IOLockUnlock(controlGate);
  messageClients(kIOMessageServicePropertyChange);return kIOReturnSuccess;
 }
 if(companion||id!=1||value>16)return kIOReturnBadArgument;
 // Registry publication has its own serialization. Do not hold the PCM
 // gate across allocations, IOKit property updates or client notifications.
 IOLockLock(controlGate);
 IOLockLock(gate);if(id==1){volume=value;gain=Audio2Gain[value];}else muted=value;
 const bool activeOut=running&&streamEnabled;
 if(result)*result=value;IOLockUnlock(gate);
 controls();IOLockUnlock(controlGate);
 if(id==1){pong_voice_volume(VoiceVolQ16[value]);}
 IOLog("PongAudio: native control kind=%u id=%u value=%u active=%u\n",unsigned(kind),id,value,unsigned(activeOut));
 messageClients(kIOMessageServicePropertyChange);return kIOReturnSuccess;
}
// The loudest sample iOS has committed since the last look, every 10 ms, with the gate held.
void IOAudio2Device::vibrate() {
 const uint64_t end=__atomic_load_n(&static_cast<Audio2Status *>(status->getBytesNoCopy())->clientOutputEnd,__ATOMIC_ACQUIRE);
 if(!readValid||end<readAt||end-readAt>Audio2Frames/2){readAt=end>480?end-480:0;readValid=true;}
 auto src=static_cast<int16_t *>(ring->getBytesNoCopy());unsigned peak=0;
 for(;readAt<end;readAt++){const int v=src[readAt%Audio2Frames];const unsigned m=unsigned(v<0?-v:v);if(m>peak)peak=m;}
 if(peak&&!pcmReported){pcmReported=true;IOLog("PongAudio: vibration asked, peak=%u\n",peak);}
 switch(pong_actuator_step(&motion,peak)) {
 case PongActuatorClick:pong_haptic_play(0,motion.strength);break;
 case PongActuatorBuzz:pong_haptic_play(PongActuatorBuzzMs,motion.strength);break;
 case PongActuatorStop:pong_haptic_play(0,0);break;
 case PongActuatorNothing:break;
 }
}
bool IOAudio2Device::fill(int32_t *dst,unsigned frames) {
 if(!gate||frames>Audio2Frames||!IOLockTryLock(gate))return false;
 if(!running){IOLockUnlock(gate);return false;}
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-origin,&ns);
 const uint64_t now=(ns/1000000000)*48000+(ns%1000000000)*48000/1000000000;
 auto st=static_cast<Audio2Status *>(status->getBytesNoCopy());
 // 22H374 write_data_to_stream publishes the exclusive committed output
 // sample position at +0x20 after copying. Never replay a previous wrap or
 // read unwritten future samples, and never fall through to another owner.
 const uint64_t end=draining?drainEnd:__atomic_load_n(&st->clientOutputEnd,__ATOMIC_ACQUIRE);
 bzero(dst,frames*2*sizeof(*dst));
 if(!streamEnabled&&!draining){IOLockUnlock(gate);return true;}
 if(!end){IOLockUnlock(gate);return true;}
 // The producer can retain its sample epoch across display sleep while a
 // new native engine clock starts at zero. Consume only committed samples;
 // never reject every future buffer because its epoch differs from ours.
 if(!readValid || end<readAt){
  // HAL normally commits several milliseconds ahead. Picking end-960
  // drops the beginning of every new short sound after a stream resume.
  // Follow the live native timeline when epochs agree; on an actual
  // producer rewind, use its earliest still-resident committed position.
  const uint64_t floor=end>Audio2Frames?end-Audio2Frames:0;
  readAt=end>=now && end-now<=Audio2Frames?(now>floor?now:floor):floor;readValid=true;
  IOLog("PongAudio: committed producer epoch end=%llu native_now=%llu read=%llu seed=%llu\n",end,now,readAt,seed);
 }
 if(end>Audio2Frames && readAt<end-Audio2Frames)readAt=end-Audio2Frames;
 const unsigned count=readAt<end?unsigned((end-readAt)<frames?(end-readAt):frames):0;
 const unsigned n=channels();auto src=static_cast<int16_t *>(ring->getBytesNoCopy());bool audible=false;uint64_t peak=0;
 for(unsigned i=0;i<count;i++)for(unsigned ch=0;ch<2;ch++) {
  const int32_t sample=src[n*((readAt+i)%Audio2Frames)+(n==2?ch:0)];
  // S16 -> Q31 followed by the declared software gain; multiplication
  // avoids undefined left shifts of negative signed samples.
  dst[2*i+ch]=muted?0:int32_t(int64_t(sample)*gain);
  const int64_t scaled=dst[2*i+ch];const uint64_t magnitude=scaled<0?uint64_t(-scaled):uint64_t(scaled);
  if(magnitude>peak)peak=magnitude;
  audible=audible || dst[2*i+ch]!=0;
 }
 if(audible && !pcmReported){pcmReported=true;IOLog("PongAudio: committed S16 native PCM converted to Q31 end=%llu read=%llu peak=%llu gain_q16=%u muted=%u\n",end,readAt,peak,gain,muted);}
 readAt+=count;
 IOLockUnlock(gate);return true;
}
// One period from the microphone, placed so that it ends at the present frame; no source: silence everywhere.
void IOAudio2Device::capture(const volatile int16_t *src,unsigned frames) {
 IOLockLock(gate);
 auto dst=static_cast<int16_t *>(ring->getBytesNoCopy());
 if(!src||!running||frames>Audio2Frames)bzero(dst,Audio2Frames*Audio2SampleBytes);
 else {
  uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-origin,&ns);
  const uint64_t now=(ns/1000000000)*48000+(ns%1000000000)*48000/1000000000;
  // CoreAudio reads 1440 frames behind the clock: a period may arrive up to 960 late, or the position is set again.
  const int64_t late=int64_t(now)-int64_t(writeAt+frames);
  if(!writeValid||late>960||late<-480) {
   const uint64_t from=now>frames?now-frames:0;
   if(!writeValid||from<writeAt||from-writeAt>Audio2Frames)bzero(dst,Audio2Frames*Audio2SampleBytes);
   else for(uint64_t i=writeAt;i<from;i++)dst[i%Audio2Frames]=0;
   writeAt=from;writeValid=true;
  }
  for(unsigned i=0;i<frames;i++)dst[(writeAt+i)%Audio2Frames]=src[i];
  __asm__ volatile("dmb ish":::"memory");writeAt+=frames;
 }
 IOLockUnlock(gate);
}
IOReturn IOAudio2Device::setStreamActive(bool enabled) {
 IOLockLock(gate);const bool changed=streamEnabled!=enabled;
 streamEnabled=enabled;if(changed)readValid=false;IOLockUnlock(gate);
 if(changed)IOLog("PongAudio: native stream kind=%u active=%u\n",unsigned(kind),enabled);
 // The Speaker button only stops the earpiece's stream: the speaker's own already runs (calls-87).
 if(!companion && (enabled || (changed && kind==Receiver)))pong_voice_loud((kind==Speaker)==enabled);
 return kIOReturnSuccess;
}
IOReturn IOAudio2DeviceUserClient::externalMethod(uint32_t s,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) {
 if(!audio||!a)return kIOReturnBadArgument;
 if(a->structureInputDescriptor||a->structureOutputDescriptor)return kIOReturnUnsupported;
 if(s==0||s==10){if(a->scalarInputCount!=(s==0?0u:1u)||a->structureInputSize||a->structureOutputSize)return kIOReturnBadArgument;
  Audio2Transition transition(requestGate);
  auto r=__atomic_load_n(&active,__ATOMIC_ACQUIRE)?audio->resumeOutput():audio->startOutput();if(!r)__atomic_store_n(&active,true,__ATOMIC_RELEASE);
  IOLog("PongAudio: client=%u selector=%u StartIO result=%x active=%u\n",clientId,s,r,__atomic_load_n(&active,__ATOMIC_ACQUIRE));
  if(a->scalarOutputCount)a->scalarOutput[0]=0;return r;}
 if(s==1||s==11){if(a->scalarInputCount!=(s==1?0u:1u)||a->structureInputSize||a->structureOutputSize)return kIOReturnBadArgument;
  stopClient();if(a->scalarOutputCount)a->scalarOutput[0]=0;return kIOReturnSuccess;}
 if(s==2){if(a->scalarInputCount!=2||a->structureInputSize||a->structureOutputSize||a->scalarOutputCount!=1)return kIOReturnBadArgument;
  const unsigned id=unsigned(a->scalarInput[0]);const auto r=audio->control(id,unsigned(a->scalarInput[1]),a->scalarOutput);
  if(!r&&audio->kind==IOAudio2Device::Microphone)notice(id,'cval',uint32_t(a->scalarOutput[0]));return r;}
 if(s==3&&audio->kind==IOAudio2Device::Baseband){  // iOS has paused the line: the new rate now
  if(!a->structureInput||a->structureInputSize<sizeof(Audio2Notice))return kIOReturnBadArgument;
  Audio2Notice n;memcpy(&n,a->structureInput,sizeof(n));return audio->setRate(unsigned(n.data[0]))?kIOReturnSuccess:kIOReturnUnsupported;}
 if(s==4&&audio->kind==IOAudio2Device::Baseband){
  uint64_t fixed;if(!a->structureInput||a->structureInputSize<sizeof(fixed))return kIOReturnBadArgument;
  memcpy(&fixed,a->structureInput,sizeof(fixed));const unsigned hz=unsigned(fixed>>32);IOLog("PongAudio: iOS asks the call line for %u Hz, it has %u\n",hz,audio->rate);
  if(hz!=8000&&hz!=16000)return kIOReturnUnsupported;
  if(hz!=audio->rate)notice(0,'conf',hz);return kIOReturnSuccess;}
 if(s==6){if(a->scalarInputCount!=2||(a->scalarInput[0]!=1&&!(audio->kind==IOAudio2Device::Baseband&&a->scalarInput[0]==2))||a->scalarInput[1]>1||a->structureInputSize||a->scalarOutputCount||a->structureOutputSize)return kIOReturnBadArgument;return audio->setStreamActive(a->scalarInput[1]!=0);}
 if(s==5){if(a->scalarInputCount!=1||(a->scalarInput[0]!=1&&!(audio->kind==IOAudio2Device::Baseband&&a->scalarInput[0]==2))||a->structureInputSize!=40||!a->structureInput)return kIOReturnBadArgument;
  if(audio->kind==IOAudio2Device::Baseband)return kIOReturnSuccess;
  const uint64_t rate=0x40e7700000000000ULL;const uint32_t n=audio->channels(),bytes=n*Audio2SampleBytes,format[]={uint32_t('lpcm'),12,bytes,1,bytes,n,16,0};
  return !memcmp(a->structureInput,&rate,8)&&!memcmp(static_cast<const uint8_t *>(a->structureInput)+8,format,32)?kIOReturnSuccess:kIOReturnUnsupported;}
 if(s==3||s==4||s==7||s==8||s==9){if(a->scalarOutputCount)a->scalarOutput[0]=0;return kIOReturnSuccess;}
 return kIOReturnUnsupported;
}
static bool diting_audio2_publish(IOService *provider,IOAudio2Device::Kind kind=IOAudio2Device::Speaker) {
 if(!audio2OutputGate&&!(audio2OutputGate=IOLockAlloc()))return false;
 // A duplicate class is a configuration error; this code is compiled into
 // the existing power archive, with its normal late metaclass registration.
 auto d=OSTypeAlloc(IOAudio2Device);if(!d)return false;
 d->kind=kind;d->companion=d->input()||kind==IOAudio2Device::Actuator||kind==IOAudio2Device::Baseband;
 if(!d->init()||!d->attach(provider)||!d->start(provider)){d->detach(provider);d->release();return false;}
 if(kind==IOAudio2Device::Speaker)ditingAudio2=d;else if(kind==IOAudio2Device::Microphone)pongAudio2Input=d;else if(kind==IOAudio2Device::Receiver)pongAudio2Receiver=d;
 d->registerService();
 static const char *const names[]={"Speaker (stereo output)","Hawking (silent input)","HPMic (microphone)","Receiver (earpiece)","Actuator (vibration)","Baseband Voice (call route)"};
 IOLog("PongAudio: %s published\n",names[kind]);return true;
}
extern "C" bool diting_audio2_fill(int32_t *dst,unsigned frames) {
 auto d=audio2Latest;if(d&&d->fill(dst,frames))return true;
 d=d==ditingAudio2?pongAudio2Receiver:ditingAudio2;return d&&d->fill(dst,frames);
}
extern "C" unsigned diting_audio2_gain_q16(void) {
 auto d=audio2Latest?audio2Latest:ditingAudio2;
 if(!d)return 65536u;
 return d->muted?0u:d->gain;
}
extern "C" void pong_audio2_capture(const volatile int16_t *src,unsigned frames) {if(pongAudio2Input)pongAudio2Input->capture(src,frames);}
