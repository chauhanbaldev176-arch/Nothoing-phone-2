/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8475 display diagnostics and, with pong_hz, the autorefresh handover.
 * Hardware counters never certify a new composed frame or physical fps. */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/thread_call.h>
#include "DitingDisplayText.h"
#include "DitingDisplayPresentation.h"
#include "DitingDisplayRefresh.h"
#include "DitingDisplayColour.h"
#include "DitingDisplaySolid.h"
#include "DitingPanelTear.h"
#include "DitingFrameStats.h"
#include "DitingDisplayFlip.h"
#include "DitingDisplayScale.h"
#include "../DitingProbe.h"
#define NATIVE_GPU_TRACE_OPTIONAL
#include "../DitingAdreno/submit/NativeGpuTrace.h"
extern "C" void native_legacy_refresh_changed(IOService *display) __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_direct[] __attribute__((weak_import));
extern "C" boolean_t pmap_valid_page(ppnum_t pn);
extern "C" void diting_adreno_dcvs_kick(bool touch) __attribute__((weak_import));

namespace {
using namespace DitingDisplay;
static Board board;
static IOMemoryMap *maps[3];
static volatile uint32_t *registers[3];
static IOLock *displayGate;
static thread_call_t solidCall;
static SolidState solidState;
static uint32_t initialized;
static uint32_t copySnapshotAttempted;
static IOService *framebuffer;
static uint32_t verifiedHz,frameHz;
static uint64_t verifiedPeriodNs;
static FrameStats frameStats;               // since the last `display`, under displayGate
static Motion motion;
extern "C" uint64_t pong_gpu_busy_us(void) __attribute__((weak_import));
extern "C" uint64_t diting_cpu_idle_mach(unsigned int cpu);
static uint32_t rateFrames;static uint64_t rateUs;  // the counter at the last `display`
static Flip flip;                           // the rest of the flip state is written only by the one frame in flight
static Scaler scaler;                       // optional QSEED3LITE 720x1608 -> 1080x2412 hardware scaler
static uint32_t flipStride,flipGiven,flipBuffers,flipPostedSlot;
static uint64_t flipFrame,flipPostedUs,flipScanout;static bool flipGpuDrew,flipInFlight;
static struct {uint32_t count,lastUs,worstUs;uint64_t totalUs;} flipStats;
static uint64_t uptimeUs() {
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000;
}
static bool read(void *, Region region, uint32_t offset, uint32_t *value) {
    if (unsigned(region) > Dsi || !registers[region]) return false;
    *value = registers[region][offset / 4];
    __asm__ volatile("dmb oshld" ::: "memory"); return true;
}
static bool write(void *,Region region,uint32_t offset,uint32_t value) {
    if(region!=Mdp || !registers[Mdp] ||
       (offset!=0x36288 && offset!=0x362b4 && offset!=0x36290 &&
        offset!=0x1418 && offset!=0x1348))return false;
    registers[Mdp][offset/4]=value;
    __asm__ volatile("dsb oshst" ::: "memory");return true;
}
static bool solidWrite(void *,Region region,uint32_t offset,uint32_t value) {
    if(region!=Mdp || !registers[Mdp] ||
       (offset!=0x5030 && offset!=0x5034 && offset!=0x503c &&
        offset!=0x7030 && offset!=0x7034 && offset!=0x703c && offset!=0x16018))return false;
    registers[Mdp][offset/4]=value;
    __asm__ volatile("dsb oshst" ::: "memory");return true;
}
static void pause(void *,unsigned us) {IODelay(us);}
static bool flipWrite(void *,Region region,uint32_t offset,uint32_t value) {
    bool allowed=offset==flip.ctl;
    for(const uint32_t pipe:Pipe)allowed|=offset==pipe+Flip::Source;
    if(region!=Mdp || !registers[Mdp] || !allowed)return false;
    __asm__ volatile("dsb sy" ::: "memory");  // the picture, and the addresses before the flush
    registers[Mdp][offset/4]=value;
    __asm__ volatile("dsb oshst" ::: "memory");return true;
}
static bool scaleWrite(void *,Region region,uint32_t offset,uint32_t value) {
    if(region!=Mdp || !registers[Mdp] || !Scaler::allowedOffset(scaler.ctl,offset))return false;
    __asm__ volatile("dsb sy" ::: "memory");
    registers[Mdp][offset/4]=value;
    __asm__ volatile("dsb oshst" ::: "memory");return true;
}
static const FlipIo flipIo={{nullptr,read},flipWrite};
static const ScaleIo scaleIo={{nullptr,read},scaleWrite};
static bool displayOn() {return DitingDisplay::capture(board,{nullptr,read},false).status==Ok;}
static void flipRestore();
// Waits for (or non-blockingly polls) a previously posted async flip. Caller must not hold displayGate.
static bool flipWaitPending(bool wait) {
    if(!flipInFlight)return true;
    const uint32_t slot=flipPostedSlot;
    if(!wait) {
        IOLockLock(displayGate);
        const bool latched=flip.phase==FlipReady && flip.latched(flipIo,slot);
        if(latched) {flipInFlight=false;++flipStats.count;}
        IOLockUnlock(displayGate);
        return latched;
    }
    unsigned spins=0;
    for(const uint64_t start=uptimeUs();;) {
        IOLockLock(displayGate);
        const uint64_t now=uptimeUs();
        const uint32_t waitUs=uint32_t(now-start);
        const uint32_t ageUs=uint32_t(now-flipPostedUs);
        const bool ready=flip.phase==FlipReady;
        const bool latched=ready && flip.latched(flipIo,slot);
        bool ok=ready;
        if(latched) {
            flipInFlight=false;++flipStats.count;flipStats.lastUs=waitUs;flipStats.totalUs+=waitUs;
            if(waitUs>flipStats.worstUs)flipStats.worstUs=waitUs;
        } else if(ready && ageUs>50000) {
            ok=flip.fail(FlipLate);flipInFlight=false;
        }
        IOLockUnlock(displayGate);
        if(latched)return true;
        if(!ok)break;
        if(spins<3) {++spins;IODelay(25);}
        else {assert_wait_timeout(reinterpret_cast<event_t>(&flipStats),THREAD_UNINT,350,kMicrosecondScale);thread_block(THREAD_CONTINUE_NULL);}
    }
    if(flip.error==FlipLate && slot && flipScanout && flipFrame) {
        auto *to=reinterpret_cast<volatile uint64_t *>(flipScanout);
        for(uint64_t i=0;i<flipFrame/8;++i)to[i]=to[i+uint64_t(slot)*Flip::Bytes/8];
    }
    flipRestore();
    IOLog("DitingDisplay: flip to buffer %u failed error=%u; copying into the first buffer from now on\n",slot,flip.error);
    return false;
}
// Posts a finished buffer. With 3 buffers (async=true), never blocks waiting for a prior unlatched flip:
// either the prior flip already latched (normal post) or we mailbox-overwrite SSPP_SRC0_ADDR in 0 us.
static bool flipTo(uint32_t slot,bool async) {
    if(flipInFlight) {
        if(async && flipBuffers>=3) {
            if(!flipWaitPending(false)) {
                IOLockLock(displayGate);
                const bool ok=displayOn() && flip.phase==FlipReady && flip.supersede(flipIo,flipPostedSlot,slot);
                if(ok) {flipPostedSlot=slot;flipPostedUs=uptimeUs();flipStats.lastUs=0;++flipStats.count;}
                IOLockUnlock(displayGate);
                if(ok)return true;
                // Fallback if prior flip latched right between check and supersede:
                if(!flipWaitPending(true))return false;
            }
        } else if(!flipWaitPending(true))return false;
    }
    IOLockLock(displayGate);
    bool ok=displayOn()?flip.post(flipIo,slot):flip.fail(FlipDisplay);
    if(ok) {flipInFlight=true;flipPostedSlot=slot;flipPostedUs=uptimeUs();}
    IOLockUnlock(displayGate);
    if(!ok) {
        IOLog("DitingDisplay: flip to buffer %u failed error=%u; copying into the first buffer from now on\n",slot,flip.error);
        return false;
    }
    return (async && flipBuffers>=3)?true:flipWaitPending(true);
}
static void flipRestore() {
    IOLockLock(displayGate);
    if(displayOn())flip.restore(flipIo);
    IOLockUnlock(displayGate);
}

}

extern "C" {
DitingDisplay::CopyDiagnostic diting_display_copy_diagnostic;
DitingDisplay::RefreshDiagnostic diting_display_refresh_diagnostic;
DitingDisplay::PanelTearDiagnostic diting_panel_tear_diagnostic;
DitingDisplay::SolidDiagnostic diting_display_solid_diagnostic;
}

namespace {
static SolidFill solidController() {
    return SolidFill({{nullptr,read},solidWrite},solidState,diting_display_solid_diagnostic);
}
static void solidFired(thread_call_param_t,thread_call_param_t) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return;
    IOLockLock(displayGate);
    auto &d=diting_display_solid_diagnostic;
    const auto before=d.stage;
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_ACQ_REL);
    auto controller=solidController();
    const uint64_t now=uptimeUs();controller.step(board,now);
    if(controller.active()) {
        unsigned delay=2000;
        if(d.stage==SolidVisible)delay=unsigned(d.expiryUs>now?d.expiryUs-now:1);
        if(delay>100000)delay=100000;
        if(d.stage==SolidPowerWait)delay=20000;
        uint64_t deadline=0;clock_interval_to_deadline(delay,NSEC_PER_USEC,&deadline);
        // The driver SDK exports the ordinary delayed-call API. Critical
        // refresh notification timing is implemented inside XNU separately.
        thread_call_enter_delayed(solidCall,deadline);
    }
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_RELEASE);
    const auto after=d.stage,error=d.error,restored=d.restored;
    IOLockUnlock(displayGate);
    if(before!=after)IOLog("DitingDisplay: solid stage=%u error=%u restored=%u; physical colour unqualified\n",after,error,restored);
}
}

// The boot loader leaves the display engine sending one picture per N panel refreshes (N=60 on two other SM8475 phones: one picture a
// second). Makes it one per refresh. Called once, only with pong_hz, on the backlight's work loop before its first panel command; USB
// snapshots serialize through displayGate. No PLL, panel command, pixel format or source is changed.
extern "C" bool diting_display_refresh_every_frame(void) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return false;
    uint32_t expected=0;
    if(!__atomic_compare_exchange_n(&copySnapshotAttempted,&expected,1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return false;
    auto &d=diting_display_copy_diagnostic;
    IOLockLock(displayGate);
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_ACQ_REL);
    d.stage=1;d.us=uptimeUs();
    Snapshot s=DitingDisplay::capture(board,{nullptr,read},true);
    d.before=s.intf[0].reg[14];d.console=refreshMismatch(board,s);
    if(d.console) {d.stage=4;d.error=s.status==Ok?5:unsigned(s.status)+1;}
    else {
        d.stage=2;
        auto &refresh=diting_display_refresh_diagnostic;
        __atomic_add_fetch(&refresh.sequence,1,__ATOMIC_ACQ_REL);
        refresh.us=d.us;
        // The controller needs the same diagnostic instance throughout the
        // disabled/enabled transition and any bounded restoration.
        const bool changed=Refresh({{nullptr,read},write,pause},refresh).run(board,s);
        refresh.endUs=uptimeUs();
        __atomic_add_fetch(&refresh.sequence,1,__ATOMIC_RELEASE);
        d.after=refresh.after;
        if(changed)d.stage=3;
        else {d.stage=4;d.error=refresh.error;}
    }
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_RELEASE);
    IOLockUnlock(displayGate);
    const bool ok=d.stage==3;
    IOLog("DitingDisplay: refresh stage=%u error=%u mismatch=%x auto before=%08x after=%08x refresh stage=%u writes=%u restored=%u; physical fps unqualified\n",
        d.stage,d.error,d.console,d.before,d.after,diting_display_refresh_diagnostic.stage,
        diting_display_refresh_diagnostic.writes,diting_display_refresh_diagnostic.restored);
    DitingProbeRecord(7,"display-copy",ok?DitingProbePass:DitingProbeSkip,
        ok?"one transfer per panel refresh":"display refresh skipped/failed; normal boot continues",d.us);
    return ok;
}
// Optional SM8475 QSEED3LITE hardware scaling (default pong_scale=720 -> 720x1608 upscaled 1.5x to 1080x2412).
// Pre-flight is strictly read-only; writes ZERO registers until pong_display_scale_apply() runs on the first iOS frame.
extern "C" void diting_display_timing_start(IOService *display);
extern "C" bool pong_display_scale_prepare(IOService *display,uint64_t fb_phys,uint32_t panel_w,uint32_t panel_h) {
    unsigned want_w=0;  // native 1080x2412 default (override with pong_scale=720 to opt in)
    PE_parse_boot_argn("pong_scale",&want_w,sizeof(want_w));
    if(want_w!=720 || panel_w!=1080 || panel_h!=2412 || fb_phys!=0xb8000000ULL)return false;
    diting_display_timing_start(display);
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return false;
    IOLockLock(displayGate);
    const bool ok=scaler.prepare(board,DitingDisplay::capture(board,{nullptr,read},true),scaleIo,
                                 uint32_t(fb_phys),panel_w,panel_h,720u,1608u);
    IOLockUnlock(displayGate);
    IOLog("DitingDisplay: scale %s (720x1608->1080x2412 pipes=%u flush=%x qs=0x%x err=%u step=%x/%x op=%x)\n",
          ok?"prepared":"skipped",scaler.pipe_count,scaler.flush,scaler.qs_version,scaler.error,
          scaler.pipes[0].step_h,scaler.pipes[0].step_v,scaler.pipes[0].op_mode);
    return ok;
}
extern "C" bool pong_display_logical_video(uint32_t *w,uint32_t *h,uint32_t *rowBytes) {
    if(scaler.phase!=ScalePrepared && scaler.phase!=ScaleActive)return false;
    if(w)*w=scaler.src_w;
    if(h)*h=scaler.src_h;
    if(rowBytes)*rowBytes=scaler.stride;
    return true;
}
extern "C" bool pong_display_scale_apply(void) {
    if(scaler.phase==ScaleActive)return true;
    if(scaler.phase!=ScalePrepared || __atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return false;
    IOLockLock(displayGate);
    const bool ok=displayOn() && scaler.apply(scaleIo);
    IOLockUnlock(displayGate);
    // Wait for the scaler's CTL_FLUSH bit to latch so pong_flip::arm() never sees FlipBusy.
    if(ok) {
        for(unsigned w=0;w<100;++w) {
            uint32_t pending=0;
            IOLockLock(displayGate);
            const bool done=read(nullptr,Mdp,scaler.ctl,&pending) && !(pending&scaler.flush);
            IOLockUnlock(displayGate);
            if(done)break;
            IODelay(250);
        }
    }
    IOLog("DitingDisplay: scale apply %s (720x1608->1080x2412 flush=%x err=%u)\n",
          ok?"ACTIVE":"FAILED",scaler.flush,scaler.error);
    return ok;
}
extern "C" bool diting_display_frames(uint32_t *frames) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return false;
    IOLockLock(displayGate);
    const Snapshot s=DitingDisplay::capture(board,{nullptr,read},false);
    IOLockUnlock(displayGate);
    *frames=s.intf[0].reg[4];return s.status==Ok;
}
// The rate iOS draws at: what the panel was measured to do, else the vsync argument, held to 60 while pong_hz is still unproven.
extern "C" unsigned pong_display_hz(void) {
    if(const uint32_t measured=__atomic_load_n(&verifiedHz,__ATOMIC_ACQUIRE))return measured;
    unsigned hz=0,wanted=0;
    if(!PE_parse_boot_argn("vsync",&hz,sizeof(hz)))PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));
    return PE_parse_boot_argn("pong_hz",&wanted,sizeof(wanted)) && wanted && hz>60?60:hz;
}
extern "C" uint64_t pong_display_period_ns(void) {
    if(const uint64_t period=__atomic_load_n(&verifiedPeriodNs,__ATOMIC_ACQUIRE))return period;
    const unsigned hz=pong_display_hz();
    return hz?1000000000ull/hz:0;
}
// Lock iOS's software VSYNC timer phase to the panel's hardware TE scanline counter (TE_LINE=0).
// Bounded to +/-200 us per tick so CADisplayLink never sees a jarring interval jump; safely returns 0 when display is off.
static bool pong_display_registers_live() {
    if(!registers[Clocks] || !registers[Mdp])return false;
    const uint32_t c0=registers[Clocks][ClockOffsets[0]/4];
    const uint32_t c1=registers[Clocks][ClockOffsets[1]/4];
    const uint32_t c2=registers[Clocks][ClockOffsets[2]/4];
    if(c0==~0u || !(c0&(1u<<31)) || (c1&0x80000001u)!=1 || (c2&0x80000001u)!=1)return false;
    return registers[Mdp][(Intf[0]+0x284)/4]&1u;
}
// The moment iOS is told the panel took a frame: this many 100 us after the panel's edge, -1 not told (console: latch).
// 70: 1.7 ms before the next edge, where the panel is thought to take it; the DIRECT line of display shows where it does.
static int latchLag=70;
extern "C" int pong_latch_lag(void) {return __atomic_load_n(&latchLag,__ATOMIC_RELAXED);}
extern "C" void pong_latch_set(int lag) {if(lag>=-1 && lag<87)__atomic_store_n(&latchLag,lag,__ATOMIC_RELAXED);}
// Nanoseconds since the panel's edge, from its line counter; ~0 when it does not run.
extern "C" uint32_t pong_display_phase_ns(void) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2 || !pong_display_registers_live())return ~0u;
    const uint32_t height=registers[Mdp][(Intf[0]+0x28c)/4]&0xffffu,line=registers[Mdp][(Intf[0]+0x2b0)/4]&0xffffu;
    return height<100u || line>=height?~0u:uint32_t(line*pong_display_period_ns()/height);
}
extern "C" int64_t pong_display_vsync_phase_adjust_ns(void) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2 || !pong_display_registers_live())return 0;
    const uint32_t height=registers[Mdp][(Intf[0]+0x28c)/4]&0xffffu;
    const uint32_t line=registers[Mdp][(Intf[0]+0x2b0)/4]&0xffffu;
    if(height<100u || line>=height)return 0;
    const uint64_t period_ns=pong_display_period_ns();
    if(!period_ns)return 0;
    // Signed distance to next TE edge (line == 0): if past halfway, advance; if early, pull back.
    const int64_t err_lines=(line<=height/2u)?-int64_t(line):int64_t(height-line);
    int64_t nudge_ns=(err_lines*int64_t(period_ns))/int64_t(height);
    if(nudge_ns>200000)nudge_ns=200000;
    if(nudge_ns<-200000)nudge_ns=-200000;
    return nudge_ns;
}
extern "C" void diting_display_rate_verified(unsigned hz) {
    __atomic_store_n(&verifiedHz,hz,__ATOMIC_RELEASE);frameHz=hz;
    if(&native_legacy_refresh_changed && framebuffer)native_legacy_refresh_changed(framebuffer);
    IOLog("DitingDisplay: the glass refreshes at %u Hz (period=%llu ns); iOS draws at that rate\n",
          hz,(unsigned long long)pong_display_period_ns());
}
extern "C" void diting_display_rate_verified_period(unsigned hz,uint64_t periodNs) {
    if(periodNs>=4000000ull && periodNs<=40000000ull)__atomic_store_n(&verifiedPeriodNs,periodNs,__ATOMIC_RELEASE);
    diting_display_rate_verified(hz);
}
// pong_flip=1: how much scanout memory the presenter maps and hands to the GPU client, 0 = the one buffer. The boot loader's splash region
// (0xb8000000, 0x2b00000 bytes) holds 3x 0xa00000 buffers (30 MiB <= 43 MiB) for async triple-buffered flipping; falls back to 2x if needed.
extern "C" uint64_t pong_flip_bytes(uint64_t framebuffer,uint64_t stride,uint64_t frame) {
    unsigned wanted=0;PE_parse_boot_argn("pong_flip",&wanted,sizeof(wanted));
    if(wanted!=1 || framebuffer!=0xb8000000 || !stride || !frame || frame>Flip::Bytes)return 0;
    uint64_t bytes=0;
    for(unsigned count=3;count>=2;--count) {
        const uint64_t span=uint64_t(count)*Flip::Bytes;
        if(span<=0x2b00000 && !pmap_valid_page(ppnum_t((framebuffer+Flip::Bytes)>>12)) &&
           !pmap_valid_page(ppnum_t((framebuffer+span-1)>>12))) {
            bytes=span;flipBuffers=count;break;
        }
    }
    if(!bytes)return 0;
    flipStride=uint32_t(stride);flipFrame=frame;return bytes;
}
// Where in that memory the GPU client puts the next frame: a buffer that is neither on the glass nor waiting to latch.
extern "C" uint32_t pong_flip_target(void) {
    if(!flipFrame || !flipBuffers || __atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2 || !__atomic_load_n(&verifiedHz,__ATOMIC_ACQUIRE))return 0;
    if(flipInFlight)(void)flipWaitPending(false);
    IOLockLock(displayGate);
    if(flip.phase==FlipOff && !solidController().active()) {
        const bool armed=flip.arm(board,DitingDisplay::capture(board,{nullptr,read},true),flipIo,0xb8000000,flipStride);
        IOLog("DitingDisplay: flip %s buffers=%u error=%u ctl=%x flush=%x\n",armed?"ready":"refused",flipBuffers,flip.error,flip.ctl,flip.flush);
    }
    uint32_t slot=0;
    if(flip.phase==FlipReady) {
        for(unsigned step=1;step<=flipBuffers;++step) {
            const uint32_t candidate=(flip.shown+step)%flipBuffers;
            if(candidate!=flip.shown && (!flipInFlight || candidate!=flipPostedSlot)) {slot=candidate;break;}
        }
    }
    flipGiven=slot*Flip::Bytes;
    IOLockUnlock(displayGate);
    return flipGiven;
}
// The GPU finished a frame at offset `drawn` (a client without flip support always answers 0, having drawn in the first buffer).
extern "C" void pong_flip_show(uint32_t drawn,uint64_t scanout) {
    flipGpuDrew=true;
    flipScanout=scanout;
    if(flip.phase!=FlipReady)return;
    if(drawn!=flipGiven) {
        IOLog("DitingDisplay: the GPU client cannot flip; rebuild the Metal plugin\n");
        IOLockLock(displayGate);flip.fail(FlipPlugin);flipInFlight=false;IOLockUnlock(displayGate);
    } else if(!flipTo(drawn/Flip::Bytes,flipBuffers>=3) && drawn) {
        // This may be the last frame for a while: put it where the display is going to look.
        auto *to=reinterpret_cast<volatile uint64_t *>(scanout);
        for(uint64_t i=0;i<flipFrame/8;++i)to[i]=to[i+drawn/8];
    }
}
extern "C" uint32_t pong_flip_shown(void) {return flip.shown*Flip::Bytes;}
// Every iOS frame that reached the scanout memory, by GPU or CPU.
extern "C" void diting_display_presented(void) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return;
    // The CPU draws only in the first buffer.
    if(!flipGpuDrew && flip.phase==FlipReady) {
        if(flipInFlight)(void)flipWaitPending(true);
        if(flip.phase==FlipReady && flip.shown)flipTo(0,false);
    }
    flipGpuDrew=false;
    if(flip.phase==FlipFailed)flipRestore();
    const uint64_t gpuBusy=&pong_gpu_busy_us?pong_gpu_busy_us():0;
    uint64_t idleUs[4];
    for(unsigned c=0;c<4;++c) {absolutetime_to_nanoseconds(diting_cpu_idle_mach(4+c),&idleUs[c]);idleUs[c]/=1000;}
    IOLockLock(displayGate);
    const uint64_t now=uptimeUs();
    const uint64_t prevLast=frameStats.last,missedBefore=frameStats.missed;
    frameStats.add(now,frameHz);
    static uint64_t gpuBefore,idleBefore[4];
    if(const uint64_t gap=now-prevLast;prevLast && gap<=50000 && frameStats.missed>missedBefore) {
        uint64_t cpu=0;
        for(unsigned c=0;c<4;++c)if(idleUs[c]>=idleBefore[c] && idleUs[c]-idleBefore[c]<gap && gap-(idleUs[c]-idleBefore[c])>cpu)cpu=gap-(idleUs[c]-idleBefore[c]);
        ++frameStats.by[FrameStats::cause(gap,gpuBusy>gpuBefore?gpuBusy-gpuBefore:0,cpu)];
    }
    gpuBefore=gpuBusy;for(unsigned c=0;c<4;++c)idleBefore[c]=idleUs[c];
    const bool late=motion.add(now,frameHz);
    const uint32_t flast=flipStats.lastUs,fb=flipBuffers;
    const bool finf=flipInFlight;
    IOLockUnlock(displayGate);
    if(late && prevLast && now-prevLast>11000 && now-prevLast<=100000) {
        static uint64_t lastLateLogUs;
        if(now-lastLateLogUs>=1000000ULL) {
            lastLateLogUs=now;
            IOLog("PONG LATE: gap=%llu us flip_last=%u us inflight=%u bufs=%u hz=%u\n",
                  (unsigned long long)(now-prevLast),flast,unsigned(finf),fb,frameHz);
        }
    }
    if(late && &diting_adreno_dcvs_kick)diting_adreno_dcvs_kick(false);
}
// 0 the picture stands still, 1 it moves, 2 it moves and frames came late. For the GPU clock.
extern "C" unsigned pong_display_motion(void) {return motion.state(uptimeUs());}

// The backlight work loop calls this only after the identified DDIC has
// accepted the requested timing. Its existing command owner remains held.
extern "C" bool diting_display_panel_rate(unsigned hz) {
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2)return false;
    IOLockLock(displayGate);
    auto &d=diting_panel_tear_diagnostic;
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_ACQ_REL);
    d.startUs=uptimeUs();d.error=d.writes=d.polls=d.restored=0;
    const Snapshot s=DitingDisplay::capture(board,{nullptr,read},true);
    const bool result=PanelTear({{nullptr,read},write,pause},d).run(board,s,hz);
    d.endUs=uptimeUs();
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_RELEASE);
    IOLockUnlock(displayGate);
    return result;
}

extern "C" void diting_display_timing_start(IOService *display) {
    if (!display) return;
    framebuffer=display;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&initialized, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    DitingProbeRecord(7, "display-timing", DitingProbeRunning, "validate SM8475 ADT; no register writes");
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("diting-dpu-timing")) : nullptr;
    if (data && data->getLength() == sizeof(board)) memcpy(&board, data->getBytesNoCopy(), sizeof(board));
    OSSafeReleaseNULL(chosen);
    if (!DitingDisplay::valid(board)) {
        IOLog("DitingDisplayTiming: SKIP invalid SM8475 ADT; no MMIO\n");
        DitingProbeRecord(7, "display-timing", DitingProbeSkip, "invalid SM8475 ADT; no MMIO");
        __atomic_store_n(&initialized, 3, __ATOMIC_RELEASE); return;
    }
    const uint64_t base[3] = {board.mdp, board.clocks, board.dsi};
    const uint32_t span[3] = {board.mdpBytes, board.clockBytes, board.dsiBytes};
    for (unsigned i = 0; i < 3; ++i) {
        IODeviceMemory *memory = IODeviceMemory::withRange(base[i], span[i]);
        maps[i] = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        if (!maps[i]) {
            for (unsigned n = 0; n <= i; ++n) OSSafeReleaseNULL(maps[n]);
            IOLog("DitingDisplayTiming: SKIP mapping failed; no MMIO\n");
            DitingProbeRecord(7, "display-timing", DitingProbeSkip, "mapping failed; no MMIO");
            __atomic_store_n(&initialized, 3, __ATOMIC_RELEASE); return;
        }
        registers[i] = reinterpret_cast<volatile uint32_t *>(maps[i]->getVirtualAddress());
    }
    displayGate=IOLockAlloc();
    if(!displayGate) {
        for(unsigned i=0;i<3;++i)OSSafeReleaseNULL(maps[i]);
        DitingProbeRecord(7,"display-timing",DitingProbeSkip,"display gate allocation failed; no writes");
        __atomic_store_n(&initialized,3,__ATOMIC_RELEASE);return;
    }
    // Optional USB-only diagnostic. It never runs at boot or holds the gate
    // during the observation interval. ONCE prevents concurrent callbacks.
    solidCall=thread_call_allocate_with_options(solidFired,nullptr,THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
    frameHz=pong_display_hz();
    // All mappings persist until reboot. The USB readers never write; only
    // pong_hz (the two bounded transitions above) and pong_flip do.
    __atomic_store_n(&initialized, 2, __ATOMIC_RELEASE);
    IOLog("DitingDisplayTiming: SM8475 readers and bounded refresh handover ready; physical present/fps unqualified\n");
    DitingProbeRecord(7, "display-timing", DitingProbePass, "read-only reader published; physical present unqualified");
}

extern "C" unsigned diting_display_solid_text(const char *command,char *out,unsigned bytes) {
    Text text{out,bytes};const auto request=parseSolid(command);
    if(request.action==3) {
        text.add("SOLID schema=1 available=0 accepted=0 reason=bad-request physical_colour=UNQUALIFIED\n");return text.used;
    }
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2 || !solidCall) {
        text.add("SOLID schema=1 available=0 accepted=0 reason=controller-unavailable physical_colour=UNQUALIFIED\n");return text.used;
    }
    IOLockLock(displayGate);
    auto &d=diting_display_solid_diagnostic;auto controller=solidController();
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_ACQ_REL);
    bool accepted=true;
    if(request.action==2)accepted=flip.phase!=FlipReady && controller.request(request.colour,request.durationMs,uptimeUs());
    else if(request.action==1)controller.cancel(uptimeUs());
    if(request.action && accepted && controller.active())thread_call_enter(solidCall);
    __atomic_add_fetch(&d.sequence,1,__ATOMIC_RELEASE);
    const auto copy=d;
    IOLockUnlock(displayGate);
    const char *names[]={"IDLE","QUEUED","APPLYING","VISIBLE","RESTORING","DONE","REJECTED","POWER_WAIT","FAILED"};
    text.add("SOLID schema=1 available=1 accepted=%u stage=%u status=%s error=%u colour=%u duration_ms=%u writes=%u restored=%u cancelled=%u start_us=%llu visible_us=%llu expiry_us=%llu end_us=%llu flush=%08x frame=%u physical_colour=UNQUALIFIED mode=%s\n",
        unsigned(accepted),copy.stage,names[copy.stage<=SolidFailed?copy.stage:SolidFailed],copy.error,copy.colour,copy.durationMs,
        copy.writes,copy.restored,copy.cancelled,(unsigned long long)copy.startUs,(unsigned long long)copy.visibleUs,
        (unsigned long long)copy.expiryUs,(unsigned long long)copy.endUs,copy.flush,copy.frame,
        copy.colour==4?"FETCH_SWAP":"CONSTANT_COLOUR");
    for(unsigned n=0;n<2;++n)text.add("SOLIDPIPE index=%u before=%08x,%08x,%08x after=%08x,%08x,%08x\n",n,
        copy.before[n][0],copy.before[n][1],copy.before[n][2],copy.after[n][0],copy.after[n][1],copy.after[n][2]);
    return text.used;
}

// The frame rate since the last note, for the log of a phone that is used without the cable. Leaves the console's own count alone.
extern "C" void pong_frames_note(void) {
    if (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) != 2) return;
    static uint64_t frames, active, missed;
    IOLockLock(displayGate);
    const FrameStats now = frameStats;
    IOLockUnlock(displayGate);
    if (now.frames < frames || uint64_t(now.activeUs) < active || now.missed < missed) frames = active = missed = 0;   // the console started a new count
    const uint64_t n = now.frames - frames, us = uint64_t(now.activeUs) - active, late = now.missed - missed;
    frames = now.frames; active = now.activeUs; missed = now.missed;
    if (us > 500000) IOLog("PONG FRAMES: %llu drawn in %llu ms of motion, %llu late\n", n, us / 1000, late);
}

extern "C" unsigned diting_display_snapshot_text(char *out, unsigned bytes) {
    Text text{out, bytes};
    if (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) != 2) {
        text.add("DISPLAY schema=1 status=SKIP reason=reader-unavailable physical_present=UNQUALIFIED\n");
        return text.used;
    }
    const uint64_t start = uptimeUs();
    IOLockLock(displayGate);
    Snapshot s = DitingDisplay::capture(board, {nullptr, read}, true);
    const uint64_t end = uptimeUs();
    const FrameStats drawn=frameStats;frameStats=FrameStats();
    const uint32_t frames=s.intf[0].reg[4],sent=rateUs?frames-rateFrames:0,every=s.intf[0].reg[14]&0xffffu;
    const uint64_t window=rateUs?start-rateUs:0;
    if(s.status==Ok) {rateFrames=frames;rateUs=start;}
    IOLockUnlock(displayGate);
    const unsigned glass10=window?unsigned(uint64_t(sent)*10000000/window):0;
    if(!window)text.add("RATE run display again in a few seconds: it counts from one call to the next\n");
    else text.add("RATE window_ms=%llu glass_fps=%u.%u panel_hz=%u iOS_hz=%u measured_hz=%u mismatch=%x\n",(unsigned long long)window/1000,
        glass10/10,glass10%10,glass10*every/10,pong_display_hz(),verifiedHz,refreshMismatch(board,s));
    text.add("FRAMES drawn=%u moving_fps=%u.%u moving_ms=%llu missed_vsyncs=%u worst_us=%u late_gpu=%u late_cpu=%u late_waiting=%u\n",drawn.frames,drawn.activeFps10()/10,
        drawn.activeFps10()%10,(unsigned long long)drawn.activeUs/1000,drawn.missed,drawn.worstUs,drawn.by[0],drawn.by[1],drawn.by[2]);
    if(&native_legacy_direct) {
        volatile uint32_t *d=native_legacy_direct;const uint32_t flips=d[0];
        text.add("DIRECT lag=%d flips=%u latch_avg_us=%u latch_max_us=%u taken_at=%u,%u,%u,%u,%u,%u,%u,%u told=%u failed=%u undrawn=%u undrawn_max_us=%u maps=%u evicted=%u refused=%u+%u to_boot=%u\n",pong_latch_lag(),flips,flips?d[5]/flips:0,d[4],
            d[9],d[10],d[11],d[12],d[13],d[14],d[15],d[16],d[17],d[18],d[19],d[20],d[1],d[6],d[2],d[7],d[8]);
        d[0]=0;d[4]=0;d[5]=0;for(unsigned i=9;i<21;++i)d[i]=0;
    }
    text.add("FLIP phase=%u error=%u shown=%u flips=%u latch_us=%u avg_us=%llu worst_us=%u\n",flip.phase,flip.error,flip.shown,flipStats.count,
        flipStats.lastUs,(unsigned long long)(flipStats.count?flipStats.totalUs/flipStats.count:0),flipStats.worstUs);
    char reason[128];
    snprintf(reason, sizeof(reason), "status=%u reads=%u frame=%u TE=%08x TS=%u physical=UNQUALIFIED",
        unsigned(s.status), s.reads, s.intf[0].reg[4], s.intf[0].reg[16], s.intf[0].stable);
    DitingProbeRecord(7, "display-timing", s.status == Ok ? DitingProbePass : DitingProbeSkip, reason, start);
    return text.used + DitingDisplay::formatSnapshot(out + text.used, bytes - text.used, board, s, start, end);
}

extern "C" unsigned diting_display_colour_text(char *out,unsigned bytes) {
    Text text{out,bytes};
    if(__atomic_load_n(&initialized,__ATOMIC_ACQUIRE)!=2) {
        text.add("COLOUR schema=1 status=SKIP reason=reader-unavailable register_writes=0 physical_colour=UNQUALIFIED\n");
        return text.used;
    }
    const uint64_t start=uptimeUs();
    IOLockLock(displayGate);
    ColourSnapshot s=captureColour(board,{nullptr,read});
    IOLockUnlock(displayGate);
    return formatColour(out,bytes,s,start,uptimeUs());
}

extern "C" void diting_display_observe_copy(uint64_t sequence) {
    if (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) != 2 || !&native_gpu_trace_enabled || !native_gpu_trace_enabled()) return;
    IOLockLock(displayGate);
    Snapshot s = DitingDisplay::capture(board, {nullptr, read}, false);
    IOLockUnlock(displayGate);
    const auto &v = s.intf[0];
    gpuTraceEvent(GpuTraceDisplayHardware, 0, sequence, unsigned(s.status), v.reg[4], s.intf[1].reg[4],
        v.panelTimestamp, v.mdpTimestamp, v.reg[10], v.reg[9], v.reg[3], v.stable, v.reg[14], v.reg[16]);
}
