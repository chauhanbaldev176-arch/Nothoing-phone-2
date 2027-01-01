/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * SM8475 stereo playback of UniXNU-diting, used by drivers/PongAudio on pong. Qualcomm wire codecs come from
 * UniXNU-sheng. The board values are diting's and were compared with pong's own device tree, vendor module and
 * resource manager: docs/audio.md. The level is limited, because the vendor's speaker protection does not run here.
 * No tone, calibration or OTP/MTP programming. The microphone (pong_audio=7) shares the worker, the DSP channel and the
 * DMA buffer; its registers are PongAudio/PongMic.h. Its failures never stop the speaker.
 * With pong_cell_voice=1 also the sound of calls, earpiece and microphone: PongAudio/PongVoice.h.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <libkern/c++/OSData.h>
#include "DitingGccVotes.h"
#include "PongFwPack.h"
#include "../PongAudio/PongTfa.h"
#include "../PongAudio/PongMic.h"
#include "../PongAudio/PongVoice.h"
#include "../PongSensors/PongSmmu.h"
extern "C" {
#include "DitingAdsp.h"
#include "DitingGpr.h"
#include "DitingAudioReach.h"
#include "DitingAudioAbi.h"
#include "GeniI2c.h"
#include "DitingPlatformResources.h"
#include "QcomRpmh.h"
IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type);
bool diting_audio2_fill(int32_t *,unsigned);
unsigned diting_audio2_gain_q16(void);
void pong_audio2_capture(const volatile int16_t *,unsigned);
volatile int32_t native_audio_stats[16];
}
namespace {
constexpr unsigned PeriodFrames=480,PeriodBytes=480*2*4,Slots=8,Port=0x2001,BufferBytes=0x10000;
// The device tree gives the audio DSP stream 0x1801 and this start of its address pool (qcom,msm-audio-ion).
constexpr uint32_t Stream=0x1801,DmaIova=0x10000000;
static_assert(Slots*PeriodBytes<=BufferBytes,"audio periods must stay in their low DMA partition");
struct Window {
 IOMemoryMap *map=nullptr;volatile uint8_t *v=nullptr;
 bool open(uint64_t pa,size_t n,IOOptionBits cache=kIOMapInhibitCache){auto d=IODeviceMemory::withRange(pa,n);map=d?d->map(kIOMapAnywhere|cache):nullptr;if(d)d->release();v=map?(volatile uint8_t *)map->getVirtualAddress():nullptr;return v;}
 unsigned r(unsigned o){unsigned x=*(volatile uint32_t *)(v+o);__asm__ volatile("dmb oshld":::"memory");return x;}
 void w(unsigned o,unsigned x){*(volatile uint32_t *)(v+o)=x;__asm__ volatile("dsb oshst":::"memory");}
};
Window gcc,pins,se;GeniI2c bus;
ShengAudioControl *ctl;
uint8_t *voiceCal;size_t voiceBytes;PongVoiceBlob voiceBlob[PongVoiceBlobs];  // voice.cal; null: calls have no sound
uint8_t *dma;volatile uint8_t *smmuBank;  // the DSP's buffers; its translation context
PongTfaField profile[3][PongTfaMaxFields];unsigned profileFields[3];  // speaker of both, "receiver" of the upper one
const uint64_t dspAddress=DmaIova|uint64_t(Stream&0xf)<<32;
const char *doing="off";
ShengAdspChannel *channel;IOLock *lock;
struct Packet{unsigned length;uint8_t data[512];} *queue;unsigned head,count;
bool (*voiceActive)(uint64_t call,bool granted);  // the modem's view of a call; null: sound of calls is off
volatile unsigned up,wanted,serving,inCall;unsigned mode;ArAnswer readBack;
unsigned requestEpoch=0,startedEpoch=0;
unsigned token=0x80000000,handle,writeToken,slotToken[Slots];bool running,bitClock;
uint64_t firstPcmAt;bool pcmAmpObserved;
unsigned graphStarts,startFailures;
uint64_t sequence,completed;
int64_t baseLead;
bool active[Slots];unsigned inflight;
uint64_t nowMs(){uint64_t n;absolutetime_to_nanoseconds(mach_absolute_time(),&n);return n/1000000;}
void fail(int step,int error){native_audio_stats[0]=-step;native_audio_stats[1]=error;IOLog("PongAudio: failed step=%d error=%d while: %s\n",step,error,doing);}
void state(void *,int value){
 IOLockLock(lock);
 __atomic_store_n(&up,value?1u:0u,__ATOMIC_RELEASE);
 if(!value){
  // A closed GLINK channel invalidates queued replies and OS readiness.
  // The DSP callback must not wait for APM or release possible live DMA.
  head=count=0;
  __atomic_store_n(&serving,0,__ATOMIC_RELEASE);
 }
 IOLockWakeup(lock,&count,false);IOLockUnlock(lock);
}
void receive(void *,const uint8_t *data,uint32_t n){IOLockLock(lock);if(n<=512&&count<32){auto &p=queue[(head+count)%32];p.length=n;memcpy(p.data,data,n);count++;}else native_audio_stats[11]++;IOLockWakeup(lock,&count,false);IOLockUnlock(lock);}
bool next(ArAnswer &answer,unsigned ms){uint64_t end=nowMs()+ms;for(;;){Packet p={};IOLockLock(lock);if(count){p=queue[head];head=(head+1)%32;count--;}else if(nowMs()<end){uint64_t dl;clock_interval_to_deadline(10,kMillisecondScale,&dl);IOLockSleepDeadline(lock,&count,dl,THREAD_UNINT);}IOLockUnlock(lock);if(p.length&&ar_parse(p.data,p.length,&answer)>0)return true;if(nowMs()>=end||!up)return false;}}
void completedWrite(const ArAnswer &a);
void completedRead(const ArAnswer &a);
bool serveOne(unsigned ms){ArAnswer a={};if(!next(a,ms))return false;if(a.opcode==AR_OP_WRITE_DONE)completedWrite(a);else if(a.opcode==AR_OP_READ_DONE)completedRead(a);return true;}
// Speaker periods are only 40 ms ahead, so every wait of the microphone keeps answering them.
void pump(unsigned ms){for(const uint64_t end=nowMs()+ms;;){if(serveOne(ms?5:0))continue;if(nowMs()>=end)return;if(!up)IOSleep(5);}}
bool send(const uint8_t *b,unsigned n){return __atomic_load_n(&up,__ATOMIC_ACQUIRE)&&n&&sheng_adsp_send(channel,b,n)==0;}
bool command(const uint8_t *b,unsigned n,unsigned opcode){
 if(n<GPR_HEADER_BYTES||!send(b,n)){native_audio_stats[1]=-35;return false;}
 unsigned expected=0;memcpy(&expected,b+16,sizeof expected);
 uint64_t end=nowMs()+2000;ArAnswer a={};
 while(nowMs()<end){
  if(!__atomic_load_n(&up,__ATOMIC_ACQUIRE)){native_audio_stats[1]=-6;return false;}
  if(!next(a,200))continue;
  // Buffer completions belong to the stream even while an APM command is
  // pending. Consuming and discarding them leaks the in-flight slots.
  if(a.opcode==AR_OP_WRITE_DONE){completedWrite(a);continue;}
  if(a.opcode==AR_OP_READ_DONE){completedRead(a);continue;}
  if(a.token!=expected)continue;
  if(a.src_port==AR_PRM_IID &&
     ((opcode==AR_OP_PRM_REQUEST && a.opcode==AR_OP_PRM_REQUEST_DONE) ||
      (opcode==AR_OP_PRM_RELEASE && a.opcode==AR_OP_PRM_RELEASE_DONE))) {
   native_audio_stats[1]=a.status;
   if(a.status)IOLog("PongAudio: PRM opcode=%x status=%u\n",opcode,a.status);
   return a.status==0;
  }
  if(a.opcode==AR_OP_GET_CFG_DONE&&opcode==AR_OP_GET_CFG){native_audio_stats[1]=a.status;readBack=a;return a.status==0;}
  if(a.opcode==AR_OP_MEM_MAP_DONE&&opcode==AR_OP_MEM_MAP){handle=a.handle;return handle!=0;}
  if(a.opcode==GPR_OP_BASIC_RESULT&&a.result_opcode==opcode){
   native_audio_stats[1]=a.status;
   if(a.status){IOLog("PongAudio: APM opcode=%x status=%u\n",opcode,a.status);return false;}
   // A successful map ACK is not its handle. Wait for MEM_MAP_DONE.
   if(opcode!=AR_OP_MEM_MAP)return true;
  }
 }
 native_audio_stats[1]=-60;
 IOLog("PongAudio: APM timeout opcode=%x token=%x\n",opcode,expected);return false;
}
bool framework(){uint8_t b[512];for(unsigned i=0;i<50&&up;i++){GprPacket p={};p.dst_domain=2;p.src_domain=3;p.src_port=Port;p.dst_port=1;p.token=++token;p.opcode=GPR_OP_APM_GET_SPF_STATE;if(send(b,gpr_encode(b,sizeof b,&p,nullptr,0))){ArAnswer a={};uint64_t end=nowMs()+1000;while(nowMs()<end){if(!next(a,100))continue;if(a.token==token&&a.opcode==GPR_OP_APM_SPF_STATE&&a.status==1)return true;}}IOSleep(100);}return false;}
bool transfer(unsigned address,const uint8_t *tx,unsigned n,uint16_t *value){bus.address=address;int r=value?geni_i2c_start_read_bytes(&bus,tx,n,2):geni_i2c_start_write_bytes(&bus,tx,n);if(r)return false;for(unsigned phase=0;phase<3;phase++){for(unsigned i=0;i<1000;i++){r=geni_i2c_poll(&bus);if(r==GeniDone){if(value)*value=(uint16_t(bus.rx&255)<<8)|uint16_t((bus.rx>>8)&255);return true;}if(r==GeniFailed)return false;IODelay(20);}if(geni_i2c_timeout(&bus)!=GeniPending)break;}return false;}
bool regRead(unsigned amp,unsigned reg,uint16_t &v){uint8_t b[]={uint8_t(reg)};return transfer(0x34+amp,b,1,&v);}
bool regWrite(unsigned amp,unsigned reg,unsigned v){uint8_t b[]={uint8_t(reg),uint8_t(v>>8),uint8_t(v)};return transfer(0x34+amp,b,3,nullptr);}
bool field(unsigned amp,unsigned id,unsigned value){uint16_t r;unsigned reg=id>>8,shift=(id>>4)&15,width=(id&15)+1;if(width+shift>16||!regRead(amp,reg,r))return false;unsigned mask=((1u<<width)-1)<<shift;if(reg>=0xf0)return (r&mask)==((value<<shift)&mask);return regWrite(amp,reg,(r&~mask)|((value<<shift)&mask));}
bool checkedField(unsigned amp,unsigned id,unsigned value) {
 if(!field(amp,id,value))return false;
 uint16_t seen=0;const unsigned shift=(id>>4)&15,width=(id&15)+1,mask=((1u<<width)-1)<<shift;
 if(!regRead(amp,id>>8,seen)||((seen&mask)>>shift)!=value) {
  IOLog("PongAudio: TFA%u field=%x requested=%x readback=%x\n",amp,id,value,seen);return false;
 }
 return true;
}
void pin(unsigned n,unsigned config,int high){
 const unsigned reg=n*0x1000,old=pins.r(reg);
 // Match Nothing's msm_pinmux_set_mux: preserve pad/ownership bits and
 // claim APPS control only when this pad advertises EGPIO presence.
 config=(old&~0x3ffu)|(config&0x3ffu);
 if(old&(1u<<11))config|=1u<<12;
 if(high>=0)pins.w(reg+4,high?2:0);
 pins.w(reg,config);
 if(high>=0)pins.w(reg+4,high?2:0);
}
void holdAmpsInReset(){if(pins.v){pin(1,1u|(1u<<9),1);pin(89,1u|(1u<<9),1);}}
void resetAmps(){holdAmpsInReset();IOSleep(10);pin(1,1u|(1u<<9),0);pin(89,1u|(1u<<9),0);IOSleep(10);}
bool setupBus(){if(!gcc.open(0x100000,0xa0000)||!pins.open(0xf100000,0xd0000))return false;if(!diting_gcc_vote_update((15u<<18)|(1u<<27),0))return false;const unsigned gates[]={0x3314cu,0x33140u,0x28004u,0x28008u,0x28610u};for(unsigned o:gates){const bool hwcg=o==0x28004u||o==0x28008u;uint64_t end=nowMs()+100;while(!diting_gcc_branch_ready(gcc.r(o),hwcg)&&nowMs()<end)IOSleep(1);if(!diting_gcc_branch_ready(gcc.r(o),hwcg))return false;}
 // Diting's i2c@a94000 pinctrl-0 is qupv3_se13_i2c_active: GPIO48/49,
 // qup13 mux1, pull-up / 2mA. GPIO52/53 mux2 selects QSPI, not this bus.
 const unsigned i2cPins[]={48,49};for(unsigned n:i2cPins)pin(n,3u|(1u<<2),-1);
 // Neither Diting TFA node supplies reset-polarity. Nothing's tfa98xx driver
 // therefore defaults to active HIGH: assert for 10ms, release LOW for 10ms.
 // Leaving these high holds both amps in reset, so their revision read NACKs.
 resetAmps();
 if(!se.open(0xa94000,0x4000))return false;unsigned proto=(se.r(GENI_FW_REVISION)>>8)&255;if(proto!=GENI_PROTO_I2C){IOLog("PongAudio: QUP1 SE5 firmware protocol=%u; I2C firmware required\n",proto);return false;}
 unsigned level=0xff;for(unsigned i=0;i<8;i++){unsigned cfg=gcc.r(0x28618+0x1c+4*i);if(((cfg>>8)&7)==0&&((cfg>>12)&3)==0&&(cfg&31)<=1){level=i;break;}}
 if(level==0xff)return false;
 se.w(0x28,se.r(0x28)|0x7f);se.w(0xe30,se.r(0xe30)|15);se.w(0x24,0x7f);se.w(0x20,1);se.w(0xe18,0);se.w(0x7c,level);se.w(GENI_CLK_CFG,0x21);se.w(GENI_SCL_COUNTERS,(5u<<20)|(11u<<10)|22);
 GeniIo io={[](void *,uint32_t o){return se.r(o);},[](void *,uint32_t o,uint32_t v){se.w(o,v);},nullptr};unsigned config=0;return geni_i2c_prepare(&bus,&io,0x34,&config)==0;
}
// call: the upper amplifier (0x34, the vendor's "handset" path) gets the receiver profile; the other one stays powered down.
bool setupAmps(bool call=false){for(unsigned a=0;a<2;a++){const unsigned p=call&&!a?2:a;uint16_t rev;if(!regRead(a,3,rev)){IOLog("PongAudio: TFA%u I2C read failed reason=%u irq=%x\n",a,bus.error,bus.error_status);return false;}IOLog("PongAudio: TFA address=%x revision=%x\n",0x34+a,rev);if(rev!=0x0b73&&rev!=0x1a73)return false;
 if(!field(a,0x0000,1)||!field(a,0x0030,0))return false;
 // Match tfa9873_specific/tfa98xx_key2: key1 alone does not unlock the
 // protected volatile optimum settings. This changes key registers only;
 // no MTP copy/program command or calibration write is issued.
 if(!regWrite(a,0x0f,0x5a6b))return false;uint16_t key;
 if(!regRead(a,0xfb,key)||!regWrite(a,0xa0,key^0x5a)||!regWrite(a,0xa1,0x5a))return false;
 if(rev==0x0b73){
 const unsigned values[][2]={{2,0x0628},{0x61,0x0183},{0x63,0x005a},{0x6f,0x0082},{0x70,0xa3eb},{0x73,0x0187},{0x83,0x071c},{0x85,0x0380},{0xd5,0x004d}};for(auto &v:values)if(!regWrite(a,v[0],v[1]))return false;}
 for(unsigned i=0;i<profileFields[p];i++) {
  const PongTfaField &f=profile[p][i];
  // The container also names a factory (MTP) bit. It is compared, never written.
  if((f.field>>8)>=0xf0){if(!field(a,f.field,f.value))IOLog("PongAudio: TFA%u factory field %x is not %x; left alone\n",a,f.field,f.value);}
  else if(!field(a,f.field,f.value)){IOLog("PongAudio: TFA%u profile field=%x not applied\n",a,f.field);return false;}
 }
 // Without the vendor's protection the boost converter stays off, as in the vendor's own receiver profile: the
 // amplifier then runs from the battery, not from its second supply of up to about 10 V.
 if(!checkedField(a,PongTfaBoost,0))return false;
 // In a call the lower amplifier plays slot 0, the call's channel. Its second input must then leave that slot: with both on one it
 // reports a slot table error (status10 bit 10, status11 bit 8) and never engages (calls-89: loudspeaker on, silent).
 if(call&&a&&(!checkedField(a,0x2643,1)||!checkedField(a,0x2603,0)))return false;
 // Nothing's TFA9873-specific init disables FS synchronization. Apply
 // the 32-bit bus format while TDM is stopped, then enable its interface.
 if(!checkedField(a,0x0480,0)||!checkedField(a,0x2000,0)||!checkedField(a,0x20c3,2)||
    !checkedField(a,0x2144,31)||!checkedField(a,0x2224,31)||
    // TDMSPKS selects the slot, TDMSPKE actually connects it to sink 0.
    // The CNT lists the selection but inherits the latter from ALSA setup;
    // our native route must perform that setup too (TFA9873 B0 field map).
    !checkedField(a,0x2300,1)||!checkedField(a,0x2000,1)||
    !checkedField(a,0x0101,0)||!checkedField(a,0x0000,1)||!checkedField(a,0x0030,0)||
    !regWrite(a,0xa1,0))return false;
 }
 return true;
}
bool amp(unsigned a,bool on){return on?checkedField(a,0x5810,0)&&checkedField(a,0x0120,1)&&checkedField(a,0x0000,0)&&checkedField(a,0x0030,1):checkedField(a,0x0030,0)&&checkedField(a,0x0000,1);}
bool amps(bool on){const bool first=amp(0,on);return amp(1,on)&&first;}
bool ampsStopped() {
 // TFA9873's manager needs the source clock to complete powerdown. Do not
 // remove MI2S first and leave its warm state machine stranded until wake.
 for(unsigned elapsed=0;elapsed<200;elapsed+=5) {
  bool stopped=true;
  for(unsigned a=0;a<2;++a) {
   uint16_t manager=0,status=0;
   if(!regRead(a,0x14,manager)||!regRead(a,0x11,status))return false;
   if(((manager>>3)&15)>=4 || (status&0x6000))stopped=false;
  }
  if(stopped)return true;
  IOSleep(5);
 }
 IOLog("PongAudio: amplifier powerdown incomplete; retain MI2S clock\n");return false;
}
bool restoreAmpRoute() {
 // Re-establish the volatile digital route at every real graph start,
 // while powered down. No reset, analog gain, protection or MTP writes.
 for(unsigned a=0;a<2;++a)
  if(!checkedField(a,0x0030,0)||!checkedField(a,0x0000,1)||
     !checkedField(a,PongTfaBoost,0)||!checkedField(a,0x0480,0)||!checkedField(a,0x2000,0)||
     !checkedField(a,0x20c3,2)||!checkedField(a,0x2144,31)||
     !checkedField(a,0x2224,31)||!checkedField(a,0x2300,1)||
     !checkedField(a,0x0101,0)||!checkedField(a,0x2000,1))return false;
 return true;
}
bool playbackClock(bool enable) {
 if(bitClock==enable)return true;
 // Qualcomm audio_prm.h CLOCK_ID_TER_MI2S_IBIT, not a GCC/DT index.
 // Diting's actual route is tertiary MI2S, 48k * two 32-bit slots. As in
 // Sheng/Pandora, PRM owns LPASS clock programming and uses its own port.
 uint8_t b[512];unsigned n=ar_prm_clock(b,sizeof b,AR_PRM_IID,++token,0x104,enable?3072000:0);
 if(!command(b,n,enable?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE))return false;
 bitClock=enable;IOLog("PongAudio: tertiary MI2S PRM clock %s 3072000Hz\n",enable?"acquired":"released");return true;
}
void ampState() {
 // Read each real amp once per start, including clock/PLL/TDM/engage state;
 // a successful DSP WRITE_DONE alone does not prove the analog path works.
 for(unsigned a=0;a<2;a++) {
  uint16_t s0=0,s1=0,s3=0,s4=0;
  if(regRead(a,0x10,s0)&&regRead(a,0x11,s1)&&regRead(a,0x13,s3)&&regRead(a,0x14,s4))
   IOLog("PongAudio: TFA%u real status10=%x status11=%x status13=%x status14=%x\n",a,s0,s1,s3,s4);
  uint16_t ctrl=0,input=0,tdm=0,sink=0;
  if(regRead(a,0,ctrl)&&regRead(a,1,input)&&regRead(a,0x20,tdm)&&regRead(a,0x23,sink))
   IOLog("PongAudio: TFA%u control=%x input=%x TDM=%x sink=%x\n",a,ctrl,input,tdm,sink);
  uint16_t attenuation=0,gain=0,pwm=0;
  if(regRead(a,2,attenuation)&&regRead(a,0x52,gain)&&regRead(a,0x58,pwm))
   IOLog("PongAudio: TFA%u INPLEV=%u AMPGAIN=%u hard_mute=%u\n",a,(attenuation>>4)&1,(gain>>5)&255,(pwm>>1)&1);
 }
}
bool setupDma(){
 const unsigned bytes=BufferBytes+unsigned((voiceBytes+4095)&~4095ull);
 uint64_t physical=0;dma=static_cast<uint8_t *>(pongContiguous(bytes,&physical));
 if(!dma){IOLog("PongAudio: no contiguous memory for the DSP\n");return false;}
 const ArmSmmu4KRange range={DmaIova,physical,bytes,ArmSmmu4KRead|ArmSmmu4KWrite,0,2};
 const char *error=pongSmmuMap(Stream,&range,1,DmaIova+bytes,&smmuBank);
 if(error)IOLog("PongAudio: SMMU stream %x: %s\n",Stream,error);
 return !error;
}
bool loadProfiles(){
 uint8_t *cnt=nullptr;size_t bytes=0;
 if(pong_fwpack_load("tfa98xx.cnt",&cnt,&bytes)){IOLog("PongAudio: no tfa98xx.cnt in the firmware pack\n");return false;}
 for(unsigned a=0;a<2;a++)profileFields[a]=pong_tfa_profile(cnt,bytes,0x34+a,"speaker",profile[a]);
 profileFields[2]=pong_tfa_profile(cnt,bytes,0x34,"receiver",profile[2]);
 IOFreeData(cnt,bytes);
 if(!profileFields[0]||!profileFields[1])IOLog("PongAudio: tfa98xx.cnt refused, fields %u %u\n",profileFields[0],profileFields[1]);
 return profileFields[0]&&profileFields[1];
}
void loadVoice(){
 if(!voiceActive)return;
 if(pong_fwpack_load("voice.cal",&voiceCal,&voiceBytes)){voiceCal=nullptr;voiceBytes=0;IOLog("PongAudio: no voice.cal in the firmware pack: calls have no sound\n");return;}
 if(profileFields[2]&&pong_voice_blobs(voiceCal,voiceBytes,voiceBlob))return;
 IOLog("PongAudio: voice.cal or the receiver profile refused: calls have no sound\n");
 IOFreeData(voiceCal,voiceBytes);voiceCal=nullptr;voiceBytes=0;
}
bool graph(unsigned opcode){uint8_t b[512];unsigned ids[]={opcode==AR_OP_GRAPH_STOP?AR_SG_PLAY:AR_SG_SPEAKER,opcode==AR_OP_GRAPH_STOP?AR_SG_SPEAKER:AR_SG_PLAY};bool ok=true;for(unsigned id:ids){unsigned n=ar_graph_command(b,sizeof b,Port,++token,opcode,id);ok=command(b,n,opcode)&&ok;}return ok;}
bool configurePlayback() {
 // APM STOP retains the graph objects, not a prepared media-format state.
 // Restore both the converter and shared-memory endpoint before each real
 // PREPARE, as AudioReach's PCM prepare path does. The existing mapped DMA
 // handle remains owned until graph teardown; no live memory is remapped.
 uint8_t b[512];ArFormat f={48000,32,2};
 // The LPASS serial endpoint also loses its prepared state when its PRM
 // clock is released. Restore Diting's real MI2S SD1 configuration too.
 unsigned n=ar_config_speaker_device(b,sizeof b,Port,++token,&f);
 if(!command(b,n,AR_OP_SET_CFG))return false;
 n=ar_config_playback_stream(b,sizeof b,Port,++token,&f);
 if(!command(b,n,AR_OP_SET_CFG))return false;
 n=ar_config_playback_shmem(b,sizeof b,Port,++token,&f);
 return command(b,n,AR_OP_SET_CFG);
}
bool openGraphs(){
 uint8_t b[512];ArFormat hw={48000,32,2},f={48000,32,2};
 bool device=false,stream=false,mapped=false;unsigned n;
 n=ar_open_speaker_device(b,sizeof b,Port,++token);
 if(!command(b,n,AR_OP_GRAPH_OPEN))goto fail;
 device=true;
 n=ar_config_speaker_device(b,sizeof b,Port,++token,&hw);
 if(!command(b,n,AR_OP_SET_CFG))goto fail;
 n=ar_open_playback_stream(b,sizeof b,Port,++token);
 if(!command(b,n,AR_OP_GRAPH_OPEN))goto fail;
 stream=true;
 n=ar_config_playback_stream(b,sizeof b,Port,++token,&f);
 if(!command(b,n,AR_OP_SET_CFG))goto fail;
 n=ar_config_playback_shmem(b,sizeof b,Port,++token,&f);
 if(!command(b,n,AR_OP_SET_CFG))goto fail;
 if(handle)return true;  // reopened after a call; the DSP still has the memory
 n=ar_map(b,sizeof b,Port,++token,dspAddress,BufferBytes+unsigned(voiceBytes));
 mapped=command(b,n,AR_OP_MEM_MAP);
 if(mapped)return true;
fail:
 // A rejected endpoint configuration must release previously opened graphs.
 // Keep the original failure, including across the cleanup acknowledgements.
 int error=native_audio_stats[1];
 if(stream){n=ar_graph_command(b,sizeof b,Port,++token,AR_OP_GRAPH_CLOSE,AR_SG_PLAY);(void)command(b,n,AR_OP_GRAPH_CLOSE);}
 if(device){n=ar_graph_command(b,sizeof b,Port,++token,AR_OP_GRAPH_CLOSE,AR_SG_SPEAKER);(void)command(b,n,AR_OP_GRAPH_CLOSE);}
 native_audio_stats[1]=error;return false;
}
uint64_t framesNow(){
 const uint64_t now=mach_absolute_time(),anchor=ctl->out_anchor_host;
 if(now<=anchor)return 0;
 uint64_t ns=0;absolutetime_to_nanoseconds(now-anchor,&ns);
 return (ns/1000000000ull)*48000+(ns%1000000000ull)*48000/1000000000ull;
}
bool submit(unsigned slot){
 auto dst=(int32_t *)(dma+slot*PeriodBytes);
 if(!diting_audio2_fill(dst,PeriodFrames))memset(dst,0,PeriodBytes);
 static PongAudioBass bass[2];static uint32_t loudPeak;
 const unsigned volQ16=diting_audio2_gain_q16();
 for(unsigned i=0;i<PeriodFrames*2;i++)dst[i]=pong_audio_no_bass(&bass[i&1],dst[i]);
 for(unsigned i=0;i<PeriodFrames;i++)pong_audio_loud_scaled(&loudPeak,dst+2*i,volQ16);
 if(!firstPcmAt)for(unsigned i=0;i<PeriodFrames*2;i++)if(dst[i]){firstPcmAt=nowMs();break;}
 __asm__ volatile("dsb sy":::"memory");
 uint8_t b[512];const unsigned request=0x10000000u|(++writeToken&0x0fffffffu);
 unsigned n=ar_write(b,sizeof b,Port,request,dspAddress+slot*PeriodBytes,handle,PeriodBytes);
 if(!send(b,n))return false;
 slotToken[slot]=request;sequence++;active[slot]=true;inflight++;return true;
}
void completedWrite(const ArAnswer &a){
 if(!__atomic_load_n(&up,__ATOMIC_ACQUIRE)||a.handle!=handle)return;
 const uint64_t addr=a.address&0xffffffffull;
 if(addr<DmaIova||addr>=DmaIova+Slots*PeriodBytes||(addr-DmaIova)%PeriodBytes)return;
 const unsigned slot=unsigned((addr-DmaIova)/PeriodBytes);
 if(!active[slot]||slotToken[slot]!=a.token)return;
 active[slot]=false;if(inflight)inflight--;
 if(a.status){fail(11,a.status);__atomic_store_n(&wanted,0,__ATOMIC_RELEASE);return;}
 completed++;ctl->out_frames=completed*PeriodFrames;
 if(completed==1)IOLog("PongAudio: first real DSP WRITE_DONE handle=%x token=%x\n",a.handle,a.token);
 if(!running)return;
 // Empty start buffers do not engage a DPSA amp. Observe after actual
 // application PCM, once per start; no synthetic tone or repeated bus poll.
 if(firstPcmAt&&!pcmAmpObserved&&nowMs()-firstPcmAt>=100) {
  pcmAmpObserved=true;IOLog("PongAudio: amp state after real nonzero PCM\n");ampState();
 }
 // AudioReach returns buffers after copying them into its own queue, not
 // necessarily after DAC playback. Keep its steady lead relative to the
 // same host timeline used by CoreAudio (UniXNU's playback sync policy).
 const int64_t now=int64_t(framesNow());
 const int64_t lead=int64_t(sequence*PeriodFrames)-now;
 if(completed==8)baseLead=lead;
 else if(completed>8 && (lead-baseLead>3*int64_t(PeriodFrames)||
                         baseLead-lead>3*int64_t(PeriodFrames))){
  const int64_t next=now+baseLead+PeriodFrames/2;
  sequence=next>0?uint64_t(next)/PeriodFrames:0;
 }
 if(!submit(slot)){fail(12,-5);__atomic_store_n(&wanted,0,__ATOMIC_RELEASE);}
}
void failedStart(int step,int error) {
 running=false;
 const bool ampStopped=amps(false)&&ampsStopped(),graphStopped=graph(AR_OP_GRAPH_STOP);
 if(ampStopped&&graphStopped)(void)playbackClock(false);
 __atomic_store_n(&wanted,0,__ATOMIC_RELEASE);
 // Three in a row: stop trying, iOS then gets the silent device instead of errors.
 if(ampStopped&&graphStopped&&++startFailures<3) {
  // A rejected start is not loss of the physical device. The next explicit
  // CoreAudio start can retry, but no automatic retry loop or false playing.
  memset(active,0,sizeof active);inflight=0;
  __atomic_and_fetch(&ctl->state,~ShengAudioOutputRunning,__ATOMIC_RELEASE);
  __atomic_or_fetch(&ctl->state,ShengAudioOutputStartFailed,__ATOMIC_RELEASE);
 } else {
  // No proven graph retirement: do not reuse buffers or advertise readiness.
  // The worker sees serving=0 and holds the amplifiers in reset.
  ctl->state=0;__atomic_store_n(&serving,0,__ATOMIC_RELEASE);
 }
 fail(step,error); // Cleanup responses must not overwrite the original error.
}
void start(){
 if(!playbackClock(true)||!restoreAmpRoute()||!configurePlayback()||!graph(AR_OP_GRAPH_PREPARE)||!graph(AR_OP_GRAPH_START)||!amps(true)){
  const int error=native_audio_stats[1];failedStart(8,error?error:-6);return;
 }
 IOSleep(10);
 // Do not label PCM playing now with a future anchor: that causes every
 // period to be consumed before HAL writes it. The shared timeline stays
 // stable from device discovery through repeated starts.
 sequence=(framesNow()+PeriodFrames-1)/PeriodFrames;
 completed=0;baseLead=0;inflight=0;firstPcmAt=0;pcmAmpObserved=false;memset(active,0,sizeof active);
 ctl->out_frames=0;running=true;startFailures=0;native_audio_stats[0]=7;native_audio_stats[1]=0;doing="playing";
 for(unsigned i=0;i<4;i++)if(!submit(i)){running=false;break;}
 if(running){__atomic_or_fetch(&ctl->state,ShengAudioOutputRunning,__ATOMIC_RELEASE);
  // The endpoint receives samples only after the initial buffers have been
  // queued. Observe its PLL/AMPS/SWS then, not before its first DMA.
  IOSleep(20);ampState();
  IOLog("PongAudio: stereo PCM output started generation=%u media_format=restored\n",++graphStarts);
 }else{
  failedStart(9,-5);
 }
}
void stop(bool drain=true){
 // WRITE_DONE means accepted by DSP, not emitted by the DAC. Stopping the
 // graph and amp immediately discards short system sounds already queued.
 // Stop submitting first, retire real outstanding writes, then retain only
 // one bounded physical queue interval. Never synthesize more PCM here.
 const unsigned queued=inflight;
 running=false;
 // A new native StartIO must wait for its own graph start, rather than
 // observing the old run bit while this stream is being drained/stopped.
 __atomic_and_fetch(&ctl->state,~ShengAudioOutputRunning,__ATOMIC_RELEASE);
 if(drain&&firstPcmAt&&up) {
  const uint64_t deadline=nowMs()+100;
  while(inflight&&up&&nowMs()<deadline) {
   (void)serveOne(5);
  }
  const unsigned tail=queued<2?20:queued>8?80:queued*10;
  for(unsigned elapsed=0;elapsed<tail&&up;elapsed+=5)IOSleep(5);
 }
 // Match the real codec shutdown order: amp/manager transition while the
 // bus still runs, then APM graph stop, then release the serial bit clock.
 const bool ampOff=amps(false)&&ampsStopped();
 const bool graphOff=graph(AR_OP_GRAPH_STOP);
 if(ampOff&&graphOff)(void)playbackClock(false);
 else IOLog("PongAudio: stop retained clock amp_off=%u graph_off=%u\n",ampOff,graphOff);
 memset(active,0,sizeof active);inflight=0;if(up)doing="ready";
}
/* ---- the microphone: on only between iOS's StartIO and StopIO of the input ---- */

constexpr unsigned MicFrames=480,MicBytes=MicFrames*2,MicSlots=4,MicOffset=0x8000;  // 10 ms, mono 16 bit
static_assert(Slots*PeriodBytes<=MicOffset&&MicOffset+MicSlots*MicBytes<=BufferBytes,"the microphone needs its own part of the DMA buffer");
enum MicState:unsigned {MicOff,MicRunning,MicFailed};
Window micWindow[PongMicBanks];
volatile unsigned micWanted,micState;unsigned micFailures,micStarts,micVotes,micToken,micSlotToken[MicSlots],micError;
bool micActive[MicSlots],micSupplied,micBlocked;unsigned micOdd;uint64_t micPeriods,micLastAt;const char *micDoing="off";
struct MicIo {
 unsigned read(PongMicBank bank,unsigned offset){return micWindow[bank].r(offset);}
 void write(PongMicBank bank,unsigned offset,unsigned value){micWindow[bank].w(offset,value);}
 void codecReset(bool asserted){pin(43,(1u<<9)|(7u<<6),!asserted);}  // wcd938x_reset_active / _sleep: 16 mA, low = reset
 void delay(unsigned us){if(us>=1000)pump((us+999)/1000+1);else{IODelay(us);pump(0);}}
} micIo;
__attribute__((require_constant_initialization)) PongMic<MicIo> mic(micIo);
bool micSubmit(unsigned slot){
 uint8_t b[512];const unsigned request=0x20000000u|(++micToken&0x0fffffffu);
 const unsigned n=ar_read(b,sizeof b,Port,request,dspAddress+MicOffset+slot*MicBytes,handle,MicBytes);
 if(!send(b,n))return false;
 micSlotToken[slot]=request;micActive[slot]=true;return true;
}
void micFail(unsigned error){if(!micError)micError=error?error:1;}  // the worker switches it off
void completedRead(const ArAnswer &a){
 const uint64_t at=(a.address&0xffffffffull)-DmaIova-MicOffset;const unsigned slot=unsigned(at/MicBytes);
 if(a.handle!=handle||at>=MicSlots*MicBytes||at%MicBytes||!micActive[slot]||micSlotToken[slot]!=a.token)return;
 micActive[slot]=false;
 if(micState!=MicRunning)return;
 // A refused buffer is skipped; a row of them ends it. The word after the size is a clock in microseconds here, not the offset it is on
 // other chips (pong run calls-17: every good buffer was thrown away): the samples start at the front.
 if(a.status||(a.data_bytes&1)||a.data_bytes>MicBytes){
  if(micOdd++<4)IOLog("PongAudio: microphone buffer skipped: status=%x bytes=%u\n",a.status,a.data_bytes);
  if(micOdd>=50){micFail(a.status);return;}
 }else{
  __asm__ volatile("dmb oshld":::"memory");
  pong_audio2_capture((const volatile int16_t *)(dma+MicOffset+slot*MicBytes),a.data_bytes/2);
  micPeriods++;micLastAt=nowMs();micOdd=0;
 }
 if(!micSubmit(slot))micFail(5);
}
bool micVote(unsigned item,bool on){
 uint8_t b[512];const unsigned bit=1u<<item;
 const unsigned n=item==2?ar_prm_clock(b,sizeof b,AR_PRM_IID,++token,AR_CLK_TX_CORE_MCLK,on?19200000:0)
                         :ar_prm_vote(b,sizeof b,AR_PRM_IID,++token,item?AR_HW_DCODEC:AR_HW_MACRO,on);
 if(on)micVotes|=bit;  // also after a timeout: then it may be held
 if(!command(b,n,on?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE))return false;
 if(!on)micVotes&=~bit;
 return true;
}
// Shared rails. Both are only ever voted on: S10 at the 1.8 V that Bluetooth and USB also ask for, BOB without a voltage.
bool micSupplies(){
 if(micSupplied)return true;
 Window db;uint8_t *copy=db.open(0x80860000,0x20000)?(uint8_t *)IOMallocData(0x20000):nullptr;
 QcomRpmhResource s10={},bob={};
 if(copy){for(unsigned i=0;i<0x20000;i+=4){const unsigned word=db.r(i);memcpy(copy+i,&word,4);}
  if(!qcom_cmd_db_find(copy,0x20000,"smpb10",&s10)&&!qcom_cmd_db_find(copy,0x20000,"bobc1",&bob)&&((s10.address>>16)&7)==4&&((bob.address>>16)&7)==4){
   diting_rpmh_init();const uint32_t rails[]={s10.address,s10.address+4,bob.address+4},values[]={1800,1,1};
   micSupplied=diting_rpmh_vote_many(rails,values,3);
  }
  IOFreeData(copy,0x20000);
 }
 OSSafeReleaseNULL(db.map);
 return micSupplied;
}
const unsigned micGraph[]={AR_SG_MIC,AR_SG_CAPTURE};unsigned micOpened,micGraphRuns;
bool micGraphCommand(unsigned opcode,unsigned i){uint8_t b[512];return command(b,ar_graph_command(b,sizeof b,Port,++token,opcode,micGraph[i]),opcode);}
bool micGraphStart(){
 uint8_t b[512];const ArFormat f={48000,16,1};
 if(!command(b,ar_open_mic_device(b,sizeof b,Port,++token),AR_OP_GRAPH_OPEN))return false;
 micOpened=1;
 if(!command(b,ar_config_mic_device(b,sizeof b,Port,++token,&f,1),AR_OP_SET_CFG)||  // mask: decimator 0
    !command(b,ar_open_capture_stream(b,sizeof b,Port,++token),AR_OP_GRAPH_OPEN))return false;
 micOpened=2;
 if(!command(b,ar_config_capture_stream(b,sizeof b,Port,++token,&f),AR_OP_SET_CFG))return false;
 for(unsigned i=0;i<2;i++)if(!micGraphCommand(AR_OP_GRAPH_PREPARE,i))return false;
 for(unsigned i=0;i<2;i++){micGraphRuns=i+1;if(!micGraphCommand(AR_OP_GRAPH_START,i))return false;}
 return true;
}
bool micRelease(){  // bias, codec, clocks, votes
 bool clean=true;
 if(mic.clocked)clean=mic.stop();else micIo.codecReset(true);
 for(unsigned i=3;i--;)if(micVotes&(1u<<i))clean=micVote(i,false)&&clean;
 if(!clean){micBlocked=true;IOLog("PongAudio: the microphone did not stop cleanly; off until the next restart\n");}
 return clean;
}
void micLost(){micIo.codecReset(true);micVotes=0;mic.clocked=mic.attached=false;micBlocked=true;}  // no DSP, no clocks: only the codec's reset pin is safe to touch
void micStop(){
 const bool failed=micError;
 __atomic_store_n(&micState,failed?MicFailed:MicOff,__ATOMIC_RELEASE);
 if(!up){micLost();micOpened=micGraphRuns=0;}
 else{
  bool clean=true;
  if(mic.clocked)mic.mute();
  while(micGraphRuns)clean=micGraphCommand(AR_OP_GRAPH_STOP,--micGraphRuns)&&clean;
  while(micOpened)clean=micGraphCommand(AR_OP_GRAPH_CLOSE,--micOpened)&&clean;
  if(!micRelease()||!clean)micBlocked=true;
 }
 memset(micActive,0,sizeof micActive);bzero(dma+MicOffset,MicSlots*MicBytes);
 pong_audio2_capture(nullptr,0);
 if(failed){if(++micFailures>=3)micBlocked=true;IOLog("PongAudio: microphone failed while: %s, error=%u register=%x; the input is silent\n",micDoing,micError,mic.reg);}
 else micDoing="off";
 native_audio_stats[1]=0;
}
bool micHardware(){  // up to the muted decimator
 native_audio_stats[1]=0;micDoing="supplies";
 bool ok=micSupplies();
 for(unsigned i=0;ok&&i<PongMicBanks;i++)if(!micWindow[i].v)ok=micWindow[i].open(kPongMicWindows[i].address,kPongMicWindows[i].bytes);
 if(ok)micDoing="DSP votes";
 for(unsigned i=0;ok&&i<3;i++)ok=micVote(i,true);
 if(ok){ok=mic.start();micDoing=mic.doing;}
 return ok;
}
void micStart(){
 micError=0;bool ok=micHardware();
 const uint64_t biased=nowMs();
 if(ok){micDoing="DSP graph";ok=micGraphStart();}
 if(ok){while(up&&micWanted&&nowMs()-biased<300)pump(5);if(!micWanted){micStop();return;}micDoing="unmute";ok=mic.unmute();}
 if(!ok){micFail(unsigned(native_audio_stats[1]));micStop();return;}
 micDoing="recording";micOdd=0;micStarts++;micLastAt=nowMs();__atomic_store_n(&micState,MicRunning,__ATOMIC_RELEASE);
 for(unsigned i=0;i<MicSlots;i++)if(!micSubmit(i))micFail(5);
 IOLog("PongAudio: microphone on, start %u\n",micStarts);
}
void micService(){
 const bool on=micState==MicRunning;
 if(on&&!micError&&nowMs()-micLastAt>500){micDoing="no data from the DSP";micFail(60);}
 if(on&&(!micWanted||micError))micStop();
 else if(!on&&micWanted&&micState!=MicFailed&&!micBlocked)micStart();
}
/* ---- a call: modem -> DSP -> earpiece and microphone -> DSP -> modem; no speech passes here ---- */

struct VoiceCall{uint64_t id;unsigned vsid;bool granted;} voiceAsked;  // under lock; id 0: no call
const char *voiceDoing="off";unsigned voiceCalls,voiceFailures,voiceGain,voiceMicOn;volatile int voiceLoud,voiceMute;uint64_t voiceRefused,voiceMuteCall;
VoiceCall voiceHand;uint64_t voiceHandUntil;  // under lock; by the USB console: a rehearsal without a call, or sound the modem side did not grant
bool voiceNow(VoiceCall &c){
 IOLockLock(lock);const bool hand=nowMs()<voiceHandUntil;c=hand?voiceHand:voiceAsked;IOLockUnlock(lock);
 if(hand)return up&&serving;
 return c.id&&up&&serving&&voiceActive(c.id,c.granted);
}
bool voiceSend(unsigned opcode,const uint32_t *words,unsigned count){
 uint8_t b[512];GprPacket p={};p.dst_domain=GPR_DOMAIN_ADSP;p.src_domain=GPR_DOMAIN_APPS;p.src_port=Port;p.dst_port=AR_APM_IID;p.token=++token;p.opcode=opcode;
 return count&&command(b,gpr_encode(b,sizeof b,&p,words,4*count),opcode);
}
bool voiceBlobSend(unsigned opcode,unsigned index){
 const PongVoiceBlob &v=voiceBlob[index];const uint64_t at=dspAddress+BufferBytes+v.offset;
 memcpy(dma+BufferBytes+v.offset,voiceCal+v.offset,v.bytes);  // each time: the DSP writes its errors into the parameters
 __asm__ volatile("dsb sy":::"memory");
 const uint32_t words[]={uint32_t(at),uint32_t(at>>32),handle,v.bytes};
 return voiceSend(opcode,words,4);
}
bool voiceLimited(unsigned limit){  // asks the DSP, not our own memory
 uint32_t w[PongVoiceWords];
 const auto ask=[&](unsigned pid){readBack={};return voiceSend(AR_OP_GET_CFG,w,pong_voice_read(w,pid))&&readBack.handle==PONG_VOICE_GAIN_IID&&readBack.parameter==pid;};
 uint32_t enable=0;
 if(ask(PONG_VOICE_PID_ENABLE))enable=readBack.value;
 else if(native_audio_stats[1]>0)enable=1;  // the module cannot tell: the DSP already confirmed switching it on, and the gain below must still be read
 const int first=native_audio_stats[1];
 const bool known=ask(PONG_VOICE_PID_GAIN);
 voiceGain=readBack.value&0xffff;
 const bool good=known&&pong_voice_limited(enable,readBack.value,limit);
 if(!good)IOLog("PongAudio: level read back enable=%x status=%d gain=%x status=%d\n",enable,first,voiceGain,native_audio_stats[1]);
 return good;
}
extern "C" void pong_backlight_prox_blank(bool blank) __attribute__((weak_import));
extern "C" void pong_touch_prox_suppress(bool suppress) __attribute__((weak_import));
static volatile uint32_t voiceVolQ16=65536u;
static inline uint32_t voiceTargetGain(bool isLoud){
 const uint32_t lim=isLoud?PONG_VOICE_GAIN_LOUD:PONG_VOICE_GAIN;
 const uint32_t floor=isLoud?0x3800u:0x1000u;  // loudspeaker stays unmistakably loud (+5..+9 dB) at every step
 const uint32_t v=__atomic_load_n(&voiceVolQ16,__ATOMIC_ACQUIRE);
 uint32_t g=floor+uint32_t((uint64_t(lim-floor)*v)/65536ull);
 return g>lim?lim:g;
}
// False: something did not close, so the speaker graph cannot come back safely.
bool voiceRun(const VoiceCall &call){
 uint32_t w[PongVoiceWords];uint8_t b[512];
 bool ok=true,clean=true,rx=false,tx=false,rxOn=false,txOn=false,clock=false,earpiece=false,loud=false,talkTried=false,muted=true,talking=true;uint64_t loudAt=0;
 uint32_t appliedVol=__atomic_load_n(&voiceVolQ16,__ATOMIC_ACQUIRE);
 unsigned registered=0;int error=0;uint64_t biased=0,checked=nowMs();
 // After a failed or unanswered command (negative) the DSP may still have done it: then it is undone too.
 auto step=[&](const char *what,bool done){if(ok&&!done){ok=false;voiceDoing=what;error=native_audio_stats[1];}return ok;};
 auto held=[&](bool done){return done||native_audio_stats[1]<0;};
 native_audio_stats[1]=0;voiceDoing="opening";voiceMicOn=0;__atomic_store_n(&voiceLoud,0,__ATOMIC_RELEASE);__atomic_store_n(&voiceVolQ16,65536u,__ATOMIC_RELEASE);  // every call starts on the earpiece at full voice gain
 if(call.id!=voiceMuteCall){voiceMuteCall=call.id;__atomic_store_n(&voiceMute,0,__ATOMIC_RELEASE);}  // and heard; a restart within it keeps the mute
 const unsigned ordinary[]={AR_SG_PLAY,AR_SG_SPEAKER};
 for(unsigned id:ordinary)if(!command(b,ar_graph_command(b,sizeof b,Port,++token,AR_OP_GRAPH_CLOSE,id),AR_OP_GRAPH_CLOSE)){voiceDoing="close the speaker graph";return false;}
 resetAmps();
 step("earpiece amplifier",setupAmps(true));
 if(ok){clock=true;step("bit clock",playbackClock(true));}
 if(ok){const bool done=voiceBlobSend(AR_OP_GRAPH_OPEN,PongVoiceRxOpen);rx=held(done);step("downlink graph",done);}
 if(ok){const bool done=voiceBlobSend(AR_OP_GRAPH_OPEN,PongVoiceTxOpen);tx=held(done);step("uplink graph",done);}
 if(ok)step("line",voiceSend(AR_OP_SET_CFG,w,pong_voice_vsid(w,call.vsid)));
 while(ok&&registered<PongVoiceCals){const bool done=voiceBlobSend(PONG_VOICE_OP_REGISTER,PongVoiceCal+registered);registered+=held(done);step("voice calibration",done);}
 if(ok)step("device calibration",voiceBlobSend(AR_OP_SET_CFG,PongVoiceDevices));
 if(ok)step("route",voiceSend(AR_OP_SET_CFG,w,pong_voice_route(w,call.vsid)));
 if(ok)step("volume step",voiceSend(AR_OP_SET_CFG,w,pong_voice_keys(w,call.vsid)));
 if(ok)step("level limit",voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,voiceTargetGain(false))));
 if(ok)step("downlink prepare",voiceBlobSend(AR_OP_GRAPH_PREPARE,PongVoiceRxGraph));
 if(ok){const bool done=voiceBlobSend(AR_OP_GRAPH_START,PongVoiceRxGraph);rxOn=held(done);step("downlink start",done);}
 if(ok)step("level limit after the start",voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,voiceTargetGain(false))));  // starting brings the calibration's own back (gain b5a, calls-21)
 if(ok)step("level limit read back",voiceLimited(PONG_VOICE_GAIN));  // no sound before the DSP itself confirms the gain
 VoiceCall now={};
 if(ok&&voiceNow(now)){earpiece=true;step("earpiece on",amp(0,true));}
 if(ok){voiceDoing="call";voiceCalls++;IOLog("PongAudio: call sound on, earpiece\n");}
 while(ok&&voiceNow(now)&&now.vsid==call.vsid){
  if(now.granted&&!talkTried){
   talkTried=true;bool talk=!micBlocked&&micHardware();biased=nowMs();
   if(talk)talk=voiceBlobSend(AR_OP_GRAPH_PREPARE,PongVoiceTxGraph);
   if(talk){talk=voiceBlobSend(AR_OP_GRAPH_START,PongVoiceTxGraph);txOn=held(talk);}
   if(!talk){muted=false;IOLog("PongAudio: call without microphone, failed while: %s, error=%d\n",micDoing,native_audio_stats[1]);if(!txOn)(void)micRelease();}
  }
  if(talkTried&&muted&&nowMs()-biased>=300){muted=false;voiceMicOn=mic.unmute();if(!voiceMicOn){mic.mute();IOLog("PongAudio: call microphone not unmuted\n");}}
  if(const bool open=!__atomic_load_n(&voiceMute,__ATOMIC_ACQUIRE);txOn&&!muted&&open!=talking){
   talking=open;voiceMicOn=open&&mic.unmute();if(!voiceMicOn)mic.mute();
   IOLog("PongAudio: call: microphone %s\n",voiceMicOn?"on":open?"not unmuted":"muted");
  }
  if(nowMs()-checked>=1000){
   checked=nowMs();step("level limit during the call",voiceLimited(loud?PONG_VOICE_GAIN_LOUD:PONG_VOICE_GAIN));
   if(*(volatile uint32_t *)(smmuBank+0x58)&0xc00001feu)step("SMMU",false);
  }
  if(const bool want=__atomic_load_n(&voiceLoud,__ATOMIC_ACQUIRE);ok&&want!=loud){
   // Louder only once the loudspeaker plays, quieter before it stops: the earpiece alone never gets the loud level for long.
   const uint32_t g=voiceTargetGain(want);
   const bool set=want?amp(1,true)&&voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,g)):
    voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,g))&&voiceLimited(PONG_VOICE_GAIN)&&amp(1,false);
   if(set){loud=want;appliedVol=__atomic_load_n(&voiceVolQ16,__ATOMIC_ACQUIRE);loudAt=loud?nowMs():0;if(loud){if(&pong_backlight_prox_blank)pong_backlight_prox_blank(false);if(&pong_touch_prox_suppress)pong_touch_prox_suppress(false);}}
   else{loud=true;__atomic_store_n(&voiceLoud,0,__ATOMIC_RELEASE);step("loudspeaker",voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,voiceTargetGain(false)))&&voiceLimited(PONG_VOICE_GAIN)&&amp(1,false));if(ok)loud=false;}
   IOLog("PongAudio: call on the %s (gain=0x%x)\n",loud?"loudspeaker":"earpiece",g);
  } else if(const uint32_t wantVol=__atomic_load_n(&voiceVolQ16,__ATOMIC_ACQUIRE);ok&&wantVol!=appliedVol){
   appliedVol=wantVol;
   const uint32_t g=voiceTargetGain(loud);
   (void)voiceSend(AR_OP_SET_CFG,w,pong_voice_limit(w,g));
   IOLog("PongAudio: call volume gain=0x%x (loud=%d)\n",g,loud);
  }
  if(loudAt&&nowMs()-loudAt>=500){loudAt=0;ampState();}  // it engages only once speech arrives
  if(ok)pump(20);
 }
 // The end: silence first, then the graphs, then the hardware under them.
 if(&pong_backlight_prox_blank)pong_backlight_prox_blank(false);
 if(&pong_touch_prox_suppress)pong_touch_prox_suppress(false);
 voiceMicOn=0;
 if(mic.clocked&&up)mic.mute();
 if(loud)clean=amp(1,false)&&clean;
 if(earpiece)clean=amp(0,false)&&ampsStopped()&&clean;
 if(!up){micLost();if(ok)voiceDoing="audio DSP lost";return false;}
 if(txOn)clean=voiceBlobSend(AR_OP_GRAPH_STOP,PongVoiceTxGraph)&&clean;
 if(micVotes)(void)micRelease();
 if(rxOn)clean=voiceBlobSend(AR_OP_GRAPH_STOP,PongVoiceRxGraph)&&clean;
 while(registered)clean=voiceBlobSend(PONG_VOICE_OP_DEREGISTER,PongVoiceCal+--registered)&&clean;
 if(rx)clean=voiceBlobSend(AR_OP_GRAPH_CLOSE,PongVoiceRxGraph)&&clean;
 if(tx)clean=voiceBlobSend(AR_OP_GRAPH_CLOSE,PongVoiceTxGraph)&&clean;
 if(clock)clean=playbackClock(false)&&clean;
 if(!ok){voiceFailures++;voiceRefused=now.id?now.id:call.id;IOLog("PongAudio: no sound for this call, failed at: %s, error=%d gain=%x\n",voiceDoing,error,voiceGain);}
 else voiceDoing=clean?"off":"closing failed";
 if(!clean)return false;
 resetAmps();
 return setupAmps()&&openGraphs();
}
// True: go on. The speaker's own graph uses the same serial port, so it is closed for the call and iOS plays into silence.
bool voiceService(){
 VoiceCall call={};
 if(!voiceCal||!voiceNow(call)||call.id==voiceRefused)return true;
 __atomic_store_n(&inCall,1u,__ATOMIC_RELEASE);
 if(micState==MicRunning)micStop();
 if(running)stop(false);
 const bool good=!bitClock&&voiceRun(call);
 native_audio_stats[1]=0;
 __atomic_store_n(&inCall,0u,__ATOMIC_RELEASE);
 return good;
}
// The DSP and the amplifiers are ready, or false: step says which part failed.
bool prepare(int &step){
 step=1;doing="wait for the audio DSP";
 for(uint64_t end=nowMs()+180000;!up&&nowMs()<end;)IOSleep(100);
 if(!up||!framework())return false;
 step=2;doing="read the amplifier container";if(!loadProfiles())return false;
 step=3;doing="amplifier bus";if(!setupBus())return false;
 step=4;doing="amplifier setup";if(!setupAmps())return false;
 // Tertiary MI2S pins: sck121, data0 122, ws123, data1 124, function1 / 8mA.
 for(unsigned n=121;n<=124;n++)pin(n,(1u<<2)|(3u<<6),-1);
 step=5;doing="DSP memory";loadVoice();if(!setupDma())return false;
 step=6;doing="DSP graph";return openGraphs();
}
// The device iOS sees stays as it was before: silent, with a running clock.
void giveUp(int step,int error){
 __atomic_store_n(&serving,0,__ATOMIC_RELEASE);ctl->state=0;
 if(step>3)(void)amps(false);  // the bus is set up from step 4 on
 holdAmpsInReset();fail(step,error);IOLog("PongAudio: silent from here on, amplifiers in reset\n");
}
void worker(void *,wait_result_t){
 int step=0;
 if(!prepare(step))giveUp(step,native_audio_stats[1]);
 else {
  ctl->state=ShengAudioOutputReady;__atomic_store_n(&serving,1,__ATOMIC_RELEASE);
  native_audio_stats[0]=7;native_audio_stats[1]=0;doing="ready";
  IOLog("PongAudio: speaker ready, level limited by %d dB, boost off\n",PongAudioLimitDb);
  for(;;){
   const bool fault=*(volatile uint32_t *)(smmuBank+0x58)&0xc00001feu;
   if(!up||fault||!__atomic_load_n(&serving,__ATOMIC_ACQUIRE)){
    doing=fault?"SMMU fault":!up?"audio DSP lost":"stop after a failed start";
    if(micState==MicRunning)micStop();
    if(running)stop(false);
    giveUp(10,-5);break;
   }
   if(mode==7&&!voiceService()){if(up)giveUp(14,native_audio_stats[1]);else continue;break;}
   const unsigned want=__atomic_load_n(&wanted,__ATOMIC_ACQUIRE);
   if(want){if(!running)start();}
   else if(running)stop();
   // A StartIO arriving while the previous stop drains cannot consume its
   // stale Running bit. Acknowledge only after this worker has reconciled
   // the current request with the actual DSP/clock/amp transition.
   if(running && __atomic_load_n(&wanted,__ATOMIC_ACQUIRE))
    __atomic_store_n(&startedEpoch,__atomic_load_n(&requestEpoch,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
   if(mode==7)micService();
   (void)serveOne(micWanted?10:100);
  }
 }
 thread_terminate(current_thread());
}
}
extern "C" bool diting_audio_real(void){return __atomic_load_n(&serving,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&inCall,__ATOMIC_ACQUIRE);}
// Before pong_speaker_start(). active: may this call's sound (still) be on? Called on the sound thread.
extern "C" void (*pong_mute_hook)(int);  // iOS's own mute of a call: patches/xnu-ios27/pong-torch.patch
static void voiceMuteSet(int on){__atomic_store_n(&voiceMute,on!=0,__ATOMIC_RELEASE);IOLog("PongAudio: call: mute wanted (%d)\n",on);}  // the call's thread switches
extern "C" void pong_voice_mute(int on){if(__atomic_load_n(&inCall,__ATOMIC_ACQUIRE))voiceMuteSet(on);}
extern "C" void pong_voice_volume(unsigned gain_q16){__atomic_store_n(&voiceVolQ16,gain_q16>65536u?65536u:gain_q16,__ATOMIC_RELEASE);}
extern "C" bool pong_voice_earpiece_active(void){return __atomic_load_n(&inCall,__ATOMIC_ACQUIRE) && !__atomic_load_n(&voiceLoud,__ATOMIC_ACQUIRE);}
extern "C" void pong_voice_enable(bool (*active)(uint64_t,bool)){voiceActive=active;pong_mute_hook=voiceMuteSet;}
// From the modem's thread: only stores and wakes. call 0 ends it; without granted only a ringing tone, not a connected call.
extern "C" void pong_voice_request(uint64_t call,unsigned vsid,bool granted){
 if(!lock||(call&&vsid!=PONG_VOICE_VSID1&&vsid!=PONG_VOICE_VSID2))return;
 IOLockLock(lock);
 if(call)voiceAsked={call,vsid,granted};
 else if(granted||!voiceAsked.granted)voiceAsked={};
 IOLockWakeup(lock,&count,false);IOLockUnlock(lock);
}
// "audio call LINE SECONDS": the whole sound of a call, microphone too, until the time is over (at most 2 minutes; 0 ends it).
extern "C" bool pong_voice_hand(unsigned line,unsigned seconds){
 if(!lock||mode!=7||!voiceCal||line<1||line>2||seconds>120)return false;
 IOLockLock(lock);
 voiceHand={(1ull<<63)|(voiceHand.id+1),line==1?PONG_VOICE_VSID1:PONG_VOICE_VSID2,true};voiceHandUntil=seconds?nowMs()+seconds*1000ull:0;
 IOLockWakeup(lock,&count,false);IOLockUnlock(lock);
 IOLog("PongAudio: call sound by hand, line %u, %u s\n",line,seconds);
 return true;
}
// From iOS's StartIO, both volume buttons at once, or the console. Only stores: the call's own thread switches the amplifier. False outside a call.
extern "C" bool pong_voice_loud(int want){
 if(!__atomic_load_n(&inCall,__ATOMIC_ACQUIRE))return false;
 const int loud=want<0?!__atomic_load_n(&voiceLoud,__ATOMIC_ACQUIRE):want!=0;
 __atomic_store_n(&voiceLoud,loud,__ATOMIC_RELEASE);IOLog("PongAudio: call: %s wanted (%d)\n",loud?"loudspeaker":"earpiece",want);return true;
}
// While the hardware does not serve, every start succeeds and nothing is played.
extern "C" int sheng_audio_request(uint32_t selector){
 if(selector>1)return -45;
 if(selector==0){__atomic_add_fetch(&requestEpoch,1,__ATOMIC_ACQ_REL);if(ctl)__atomic_and_fetch(&ctl->state,~ShengAudioOutputStartFailed,__ATOMIC_RELEASE);}
 __atomic_store_n(&wanted,selector==0?1u:0u,__ATOMIC_RELEASE);if(lock)IOLockWakeup(lock,&count,false);return 0;
}
extern "C" bool diting_audio_start_ready(void){return !diting_audio_real() || (__atomic_load_n(&wanted,__ATOMIC_ACQUIRE) && __atomic_load_n(&startedEpoch,__ATOMIC_ACQUIRE)==__atomic_load_n(&requestEpoch,__ATOMIC_ACQUIRE) && (__atomic_load_n(&ctl->state,__ATOMIC_ACQUIRE)&ShengAudioOutputRunning));}
// The input's StartIO and StopIO. The microphone needs about half a second; if it fails the input simply stays silent.
extern "C" void pong_mic_request(bool on){
 if(mode!=7||!lock||(on&&(micBlocked||!serving)))return;
 if(on&&micState==MicFailed)__atomic_store_n(&micState,MicOff,__ATOMIC_RELEASE);
 __atomic_store_n(&micWanted,on?1u:0u,__ATOMIC_RELEASE);IOLockWakeup(lock,&count,false);
 for(unsigned i=0;on&&i<150&&micState==MicOff&&!micBlocked&&diting_audio_real();i++)IOSleep(10);
}
// After the device is published. The boot option has been checked by the caller.
extern "C" void pong_speaker_start(unsigned pongAudio){
 mode=pongAudio;if((mode!=3&&mode!=7)||lock)return;
 auto shared=sheng_audio_memory(ShengAudioMemoryControl);ctl=shared?static_cast<ShengAudioControl *>(shared->getBytesNoCopy()):nullptr;
 OSSafeReleaseNULL(shared);
 queue=static_cast<Packet *>(IOMallocZeroData(32*sizeof(Packet)));lock=ctl&&queue?IOLockAlloc():nullptr;
 if(!lock){fail(1,-12);return;}
 const ShengAdspClient client={state,receive};channel=sheng_adsp_channel("adsp_apps",512,20,1,&client,nullptr);
 thread_t t=nullptr;if(!channel||kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS){fail(1,-12);return;}thread_deallocate(t);
}
extern "C" unsigned pong_audio_usb_command(char *out,unsigned room){
 const int n=snprintf(out,room,"AUDIO mode=%u real=%u running=%u wanted=%u step=%d error=%d doing=%s limit_db=%d dsp_up=%u starts=%u periods_done=%llu inflight=%u dropped_replies=%d\nMIC state=%u wanted=%u doing=%s error=%u starts=%u failures=%u blocked=%u periods_done=%llu slot=%u register=%x\nCALL enabled=%u asked=%u doing=%s calls=%u failures=%u microphone=%u gain=%x loud=%d\n",
  mode,serving,running,wanted,native_audio_stats[0],native_audio_stats[1],doing,mode==3||mode==7?PongAudioLimitDb:0,up,graphStarts,completed,inflight,native_audio_stats[11],
  micState,micWanted,micDoing,micError,micStarts,micFailures,micBlocked,micPeriods,mic.slot,mic.reg,voiceCal!=nullptr,voiceAsked.id!=0,voiceDoing,voiceCalls,voiceFailures,voiceMicOn,voiceGain,voiceLoud);
 return n<=0?0:unsigned(n)<room?unsigned(n):room-1;
}
