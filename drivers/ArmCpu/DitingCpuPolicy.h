/* SPDX-License-Identifier: MIT
 * Diting EPSS requests, native LUTs and 4+3+1 topology. Register facts:
 * NothingOSS SM8475 cpufreq-hw; per-core DCVS follows upstream EPSS.
 * diting_cpu_policy=0 disables votes, 1 selects load-based scaling and
 * 2 (default) holds the highest allowed non-boost request in each domain.
 * EPSS/LMh still controls actual voltage, frequency and thermal mitigation;
 * modes 1 and 2 also lower the request while a TSENS sensor is at 95 C or more.
 */
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "DitingCpuFrequency.h"
#ifdef DITING_GUEST_24B156
#include "../DitingPower/DitingPlatformResources.h"
extern "C" unsigned pong_display_hz(void),pong_display_motion(void); // DitingDisplayTiming.cpp
#endif
extern "C" uint64_t diting_cpu_idle_mach(unsigned int);
extern "C" {
extern uint32_t pong_main_pulls[2] __attribute__((weak_import));  // pong-fast-core.patch
volatile DitingCpuFrequencySnapshot diting_cpu_frequency_diagnostic={1,sizeof(DitingCpuFrequencySnapshot)};
}
namespace DitingCpuPolicy {
struct Domain {
    unsigned first,count,cap_khz;
    IOMemoryMap *map=nullptr;
    volatile uint32_t *regs=nullptr,*pdmem=nullptr;
    unsigned khz[40]{},levels=0,down=0;
    bool live=false;
};
static Domain domains[]={{0,4,1804800},{4,3,2496000},{7,1,2995200}};
static IOMemoryMap *pdmem_map;
#ifdef DITING_GUEST_24B156
static unsigned mode=1,started;
#else
static unsigned mode=2,started;
#endif
static volatile uint32_t last_busy[3];
static volatile uint32_t *tsens[2];
static uint32_t answered;
static unsigned thermal=100;
static void stop() __attribute__((noreturn));
static void stop()
{thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);__builtin_unreachable();}
static bool prepare(Domain &d,unsigned index)
{
    auto memory=IODeviceMemory::withRange(0x17d91000ull+index*4096,4096);
    if(!memory)return false;
    d.map=memory->map(kIOMapAnywhere|kIOMapInhibitCache);memory->release();
    if(!d.map)return false;
    d.regs=reinterpret_cast<volatile uint32_t *>(d.map->getVirtualAddress());
    // EPSS must already be enabled by board firmware. Never start a PLL by
    // writing a performance index into a disabled frequency domain.
    if(!(d.regs[0]&1))return false;
    unsigned previous=0;
    for(unsigned i=0;i<40;++i) {
        const uint32_t row=d.regs[(0x100+4*i)/4];
        const unsigned src=row>>30,cores=(row>>16)&15;
        const unsigned khz=src?(row&255)*19200u:300000u;
        if(i && khz==previous)break;
        if(khz<300000 || khz>3200000 || (i && khz<previous))return false;
        previous=khz;
        // DT max_cores=4 in all three frequency domains. Different core
        // counts mark boost rows; preserve their LUT indices but skip them.
        if(cores==4 && khz<=d.cap_khz)d.khz[i]=khz;
        d.levels=i+1;
    }
    const unsigned current=d.regs[0x320/4];
    if(d.levels<2 || current>=d.levels)return false;
    bool usable=false;for(unsigned i=0;i<d.levels;++i)usable|=d.khz[i]!=0;
    if(!usable)return false;
    d.pdmem=reinterpret_cast<volatile uint32_t *>(pdmem_map->getVirtualAddress()+0x804+4*index);
    d.live=true;
    IOLog("Diting CPU: EPSS domain%u CPU%u-%u LUT=%u cap=%u kHz per-core=%u\n",
        index,d.first,d.first+d.count-1,d.levels,d.cap_khz,unsigned(d.regs[0xb0/4]&1));
    return true;
}
static void request(Domain &d,unsigned selected)
{
    // The domain's first PERF_STATE is insufficient in per-core DCVS mode.
    // All offsets remain inside this domain's Diting EPSS window. PDMEM is
    // the matching vendor perf-lock request, not a voltage/thermal override.
    const unsigned count=(d.regs[0xb0/4]&1)?d.count:1;
    bool changed=*d.pdmem!=selected;
    for(unsigned c=0;c<count;++c)changed|=d.regs[0x320/4+c]!=selected;
    if(!changed)return;
    *d.pdmem=selected;
    for(unsigned c=0;c<count;++c)d.regs[0x320/4+c]=selected;
    __asm__ volatile("dsb oshst":::"memory");
}
static unsigned allowed(const Domain &d){return d.cap_khz/100*thermal;}
// The cores' shared cache has a clock of its own that nothing here ever voted: "qcom,epss-l3" (Linux osm-l3.c), table at 0x100 as the
// cores' domains, vote at 0x90, nothing else touched. After qiumochen/UniXNU-zizhan's PongCpuPolicy.h (same SM8475, MIT/BSD): below the
// boot loader's vote animations got worse there, so that vote is the least; the top one while the screen is being used.
extern "C" void pong_frames_note(void) __attribute__((weak_import));
static volatile uint32_t *l3;
static unsigned l3_khz[40],l3_levels,l3_boot;
static void prepare_l3()
{
    auto memory=IODeviceMemory::withRange(0x17d90000ull,4096);
    IOMemoryMap *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    if(memory)memory->release();
    if(!map)return;
    auto *regs=reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    bool good=regs[0]&1;
    for(unsigned i=0;good && i<40;++i) {
        const uint32_t row=regs[(0x100+4*i)/4];
        const unsigned khz=(row>>30)?(row&255)*19200u:300000u;
        if(i && khz==l3_khz[i-1])break;
        good=khz>=300000 && khz<=3200000 && (!i || khz>l3_khz[i-1]);
        l3_khz[i]=khz;l3_levels=i+1;
    }
    l3_boot=regs[0x90/4];
    good=good && l3_levels>=2 && l3_boot<l3_levels;
    IOLog("Diting CPU: L3 enabled=%u levels=%u top=%u kHz boot vote=%u, %s\n",regs[0]&1,l3_levels,l3_levels?l3_khz[l3_levels-1]:0,l3_boot,good?"voted":"left alone");
    if(good)l3=regs;else map->release();
}
static void vote_l3(bool top,bool warm,bool screen_on)
{
    // Drop to lowest L3 when screen is off, half boot vote when static/idle, boot vote during touch/motion,
    // and top only during heavy active motion at full thermal headroom (prevents idle 1593 MHz baking).
    const unsigned idle_vote=l3_boot/2;
    const unsigned wanted=!screen_on?0u:(top && thermal>=80?l3_levels-1:(warm?l3_boot:idle_vote));
    if(!l3 || l3[0x90/4]==wanted)return;
    l3[0x90/4]=wanted;
    __asm__ volatile("dsb oshst":::"memory");
}
// How often the fast cores ran far below what was asked while busy: the hardware's own limiter, which no request can lift.
static volatile uint32_t asked[3],held_back[3];
static uint32_t thermal_cool_streak;
static uint64_t thermal_last_ns;
extern "C" unsigned diting_cpu_thermal_pct(void) {return __atomic_load_n(&thermal,__ATOMIC_RELAXED);}
extern "C" int diting_battery_temp_centic(void) __attribute__((weak_import));
static uint32_t batt_cool_streak;
static unsigned batt_cap_pct=100;
// TSENS v2 as in Linux tsens-v2.c: Sn_STATUS at TM+0xa0, bits 11:0 signed 0.1 C, bit 21 valid.
static void map_tsens()
{
    const uint64_t tm[2]={0x0c263000,0x0c265000};
    for(unsigned i=0;i<2;++i) {
        auto memory=IODeviceMemory::withRange(tm[i],4096);
        IOMemoryMap *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        if(memory)memory->release();
        if(map)tsens[i]=reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    }
}
static void check_thermal(uint64_t now_ns)
{
    if(thermal_last_ns && now_ns>=thermal_last_ns && now_ns-thermal_last_ns<1000000000ULL)return;
    thermal_last_ns=now_ns;
    int hottest=-2048;uint32_t now=0;
    for(unsigned n=0;n<32;++n)if(tsens[n/16]) {
        const uint32_t status=tsens[n/16][0xa0/4+n%16];
        if(!(status&(1u<<21)))continue;
        const int value=int(status<<20)>>20;
        if(value<-400 || value>1500)continue;
        now|=1u<<n;
        if(value>hottest)hottest=value;
    }
    const bool silent=(answered&~now)!=0;
    answered|=now;
    if(hottest==-2048)return;
    unsigned limit=thermal;
    if(hottest>=950) {limit=40;thermal_cool_streak=0;}
    else if(hottest>=870) {limit=thermal>40?thermal-10:40;thermal_cool_streak=0;}
    else if(hottest>=820 && thermal>80) {limit=thermal-10;thermal_cool_streak=0;}
    else if(hottest<760) {
        // A sensor that stopped answering may be the hot one, or its core only asleep: wait longer.
        if(++thermal_cool_streak>=(silent?5:2)) {thermal_cool_streak=0;limit=thermal<100?thermal+10:100;}
    } else {thermal_cool_streak=0;}
    // Safe APSS-side battery thermal load shed (pong prop 10 is uA so ADSP keeps charging policy).
    if(&diting_battery_temp_centic) {
        const int bt=diting_battery_temp_centic();
        if(bt>-900000) {
            unsigned want=batt_cap_pct;
            if(bt>=4800) {want=40;batt_cool_streak=0;}
            else if(bt>=4500) {want=want>60?60:want;batt_cool_streak=0;}
            else if(bt>=4200) {want=want>80?80:want;batt_cool_streak=0;}
            else if((batt_cap_pct<=40 && bt<4600) || (batt_cap_pct<=60 && bt<4300) || (batt_cap_pct<=80 && bt<4000)) {
                if(++batt_cool_streak>=2) {batt_cool_streak=0;want=batt_cap_pct<100?batt_cap_pct+20:100;}
            } else {batt_cool_streak=0;}
            if(want!=batt_cap_pct) {
                IOLog("Diting CPU: batt %d.%02d C, batt_tier cap %u%% -> %u%%\n",bt/100,(bt<0?-bt:bt)%100,batt_cap_pct,want);
                batt_cap_pct=want;
            }
            if(limit>batt_cap_pct)limit=batt_cap_pct;
        }
    }
    if(limit!=thermal)IOLog("Diting CPU: %d.%d C%s, thermal limit %u%% -> %u%%\n",hottest/10,hottest%10,silent?" (sensor silent)":"",thermal,limit);
    __atomic_store_n(&thermal,limit,__ATOMIC_RELEASE);
}
static unsigned highest(const Domain &d)
{
    unsigned selected=40;
    for(unsigned i=0;i<d.levels;++i)if(d.khz[i] && (selected==40 || d.khz[i]<=allowed(d)))selected=i;
    return selected;
}
// The fast cores stay at 60% or more for half a second after a touch, at 100% when a frame has 8 ms instead of 16: encoding one took
// 4.5 to 7.4 ms (run hz-2), and one busy thread per frame does not reach the load that raises the clock. The same while the picture
// coasts, and all of it once frames come late (encoding is what the next frame waits for, run gov-1). The temperature cap still wins.
#ifdef DITING_GUEST_24B156
static unsigned motion() {return pong_display_motion();} // Keep floor during coasting/scroll deceleration > 1 s after touch.
#endif
static uint32_t touched;
// The first touch after a pause: raise the clock now, not when the worker looks next (up to 32 ms, four frames).
extern "C" void diting_cpu_kick(void)
{
    if(!__atomic_exchange_n(&touched,1,__ATOMIC_ACQ_REL))thread_wakeup(event_t(&touched));
}
static void pause_or_touch(unsigned ms)
{
    assert_wait_timeout(event_t(&touched),THREAD_UNINT,ms,NSEC_PER_MSEC);
    if(__atomic_load_n(&touched,__ATOMIC_ACQUIRE))thread_wakeup(event_t(&touched)); // touched before we waited
    thread_block(THREAD_CONTINUE_NULL);
    __atomic_store_n(&touched,0,__ATOMIC_RELEASE);
}
static unsigned floor_khz(const Domain &d)
{
#ifdef DITING_GUEST_24B156
    if(d.first && diting_power_display_on()) {
        const unsigned moving=motion();
        // The X2 builds and draws the frames (pong-fast-core.patch): at half its clock it is slower than the A710s it relieves.
        if(d.first==7 && moving)return d.cap_khz/10*8;
        // Balanced efficiency floor: 50% during smooth motion/touch, 70% only when late frames occur.
        if(moving>1)return d.cap_khz/10*7;
        if(moving || diting_power_touch_recent(200000))return d.cap_khz/2;
    }
#endif
    (void)d;return 0;
}
static void publish_frequency()
{
    auto &out=diting_cpu_frequency_diagnostic;
    __atomic_fetch_add(&out.sequence,1,__ATOMIC_ACQ_REL);
    uint64_t stamp=0;absolutetime_to_nanoseconds(mach_absolute_time(),&stamp);
    out.timestamp_ns=stamp;out.mode=mode;
    for(unsigned i=0;i<3;++i) {
        const Domain &d=domains[i];auto &row=out.domains[i];
        row.first=d.first;row.count=d.count;row.live=d.live;row.levels=d.levels;
        row.enabled=d.live?d.regs[0]:0;
        const bool readable=d.live && (row.enabled&1);
        row.per_core=readable?d.regs[0xb0/4]&1:0;
        row.domain_state=readable?d.regs[0x20/4]:0;
        row.limit_status=readable?d.regs[0x30c/4]:0;
        row.pdmem_index=readable?*d.pdmem:UINT32_MAX;
        const unsigned top=highest(d);
        row.highest_khz=top<40?d.khz[top]:0;
        for(unsigned c=0;c<4;++c) {
            const unsigned index=readable && c<(row.per_core?d.count:1)?d.regs[0x320/4+c]:UINT32_MAX;
            row.request[c]=index;
            row.request_khz[c]=index<d.levels?d.khz[index]:0;
        }
    }
    __atomic_fetch_add(&out.sequence,1,__ATOMIC_RELEASE);
}
static void worker(void *,wait_result_t)
{
    IOSleep(3000);
    auto memory=IODeviceMemory::withRange(0x17d09000,4096);
    if(memory){pdmem_map=memory->map(kIOMapAnywhere|kIOMapInhibitCache);memory->release();}
    if(!pdmem_map){IOLog("Diting CPU: EPSS skipped: PDMEM unavailable\n");publish_frequency();stop();}
    map_tsens();prepare_l3();
    unsigned live=0;
    for(unsigned i=0;i<3;++i) {
        Domain &d=domains[i];
        if(prepare(d,i))++live;
        else if(d.map){d.map->release();d.map=nullptr;d.regs=nullptr;}
    }
    if(!live){IOLog("Diting CPU: EPSS skipped: no valid native LUT\n");publish_frequency();stop();}
    if(mode==2) {
        for(auto &d:domains)if(d.live) {
            const unsigned selected=highest(d);
            request(d,selected);
            IOLog("Diting CPU: CPU%u-%u fixed request %u kHz (LUT%u), hardware limits retained\n",
                d.first,d.first+d.count-1,d.khz[selected],selected);
        }
        publish_frequency();
        for(;;) {
            // No idle accounting or 32 ms governor in fixed mode. Only
            // restore a lost request; do not clear LMh status or interpret
            // a thermally clamped DOMAIN_STATE sample as a permanent cap.
            IOSleep(500);live=0;uint64_t retry_ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&retry_ns);check_thermal(retry_ns);
            for(auto &d:domains)if(d.live) {
                if(!(d.regs[0]&1)){d.live=false;continue;}
                request(d,highest(d));++live;
            }
            publish_frequency();
            if(!live)stop();
        }
    }
    uint64_t idle[8];for(unsigned c=0;c<8;++c)idle[c]=diting_cpu_idle_mach(c);
    uint64_t stamp=mach_absolute_time();
    for(;;) {
#ifdef DITING_GUEST_24B156
        const bool quick=diting_power_display_on() && (diting_power_touch_recent(250000) || motion());
        pause_or_touch(!diting_power_display_on()?1000:quick?8:120);  // one frame: at 20 ms the clock rose two frames after the work
#else
        const bool quick=false;
        IOSleep(32);
#endif
        const uint64_t now=mach_absolute_time(),elapsed=now-stamp;stamp=now;
        if(!elapsed)continue;
        uint64_t now_ns=0;absolutetime_to_nanoseconds(now,&now_ns);
        check_thermal(now_ns);
        unsigned busy[8]{};bool valid[8]{};
        for(unsigned c=0;c<8;++c) {
            const uint64_t value=diting_cpu_idle_mach(c);
            if(value!=UINT64_MAX && idle[c]!=UINT64_MAX && value>=idle[c]) {
                const uint64_t delta=value-idle[c];
                busy[c]=delta>=elapsed?0u:unsigned(100-(delta*100/elapsed));valid[c]=true;
            }
            idle[c]=value;
        }
        for(unsigned di=0;di<3;++di)if(domains[di].live) {
            Domain &d=domains[di];
            unsigned load=0;bool sampled=false;
            for(unsigned c=d.first;c<d.first+d.count;++c)if(valid[c]) {
                sampled=true;if(busy[c]>load)load=busy[c];
            }
            if(!sampled)continue;
            __atomic_store_n(&last_busy[di],load,__ATOMIC_RELAXED);
            const unsigned current=d.regs[0x320/4];
            if(current>=d.levels){d.live=false;continue;}
            if(load>=50 && d.khz[current]>=d.cap_khz/10*9) {
                asked[di]=asked[di]+1;
                if((d.regs[0x20/4]&255)*19200u<d.khz[current]/10*7)held_back[di]=held_back[di]+1;
            }
            unsigned freq=d.khz[current];if(!freq)freq=d.cap_khz;
            uint64_t requested=uint64_t(freq)*load*125/10000;
            // A busy big/prime domain goes to its cap at once; A510 scales proportionally until >= 95% (avoids pinning E-cores at 1.8 GHz).
            if(load>=(d.first?80u:95u))requested=d.cap_khz;
            if(requested<floor_khz(d))requested=floor_khz(d);
            // Bit 2 of 0x30c is a latched interrupt (Linux qcom-cpufreq-hw: GT_IRQ_STATUS), not a present limit, and 0x20 is the
            // present clock: capping by them locked the CPU at its lowest clock after one event (run combo-4). The hardware limits itself.
            const unsigned cap=allowed(d);
            unsigned selected=40,last=40;
            for(unsigned i=0;i<d.levels;++i)if(d.khz[i] && (last==40 || d.khz[i]<=cap)) {
                last=i;if(d.khz[i]>=requested){selected=i;break;}
            }
            if(selected==40)selected=last;
            if(selected==40){d.down=0;continue;}
            if(selected==current){d.down=0;request(d,selected);continue;}
            if(d.khz[selected]<freq && freq<=cap && ++d.down<(quick?10u:4u))continue;
            d.down=0;
            request(d,selected);
        }
#ifdef DITING_GUEST_24B156
        const bool disp_on=diting_power_display_on()!=0;
        const bool l3_warm=disp_on && (diting_power_touch_recent(1000000) || motion()!=0);
        vote_l3(disp_on && (last_busy[1]>=85 || last_busy[2]>=85),l3_warm,disp_on);
        static uint64_t next_note;
        uint64_t note_ns=0;absolutetime_to_nanoseconds(stamp,&note_ns);
        if(note_ns>=next_note && diting_power_display_on()) {
            next_note=note_ns+30000000000ull;
            if(&pong_frames_note)pong_frames_note();
            IOLog("Diting CPU: busy at full request %u/%u/%u, held far below it %u/%u/%u, thermal=%u%% L3 vote=%u state=%u MHz\n",
                asked[0],asked[1],asked[2],held_back[0],held_back[1],held_back[2],thermal,l3?l3[0x90/4]:0,l3?(l3[0x20/4]&255)*192/10:0);
        }
#endif
        publish_frequency();
    }
}
static void start()
{
    if(__atomic_exchange_n(&started,1,__ATOMIC_ACQ_REL))return;
    PE_parse_boot_argn("diting_cpu_policy",&mode,sizeof mode);
    if(!mode)return;
    if(mode>2){IOLog("Diting CPU: invalid diting_cpu_policy=%u; EPSS votes skipped\n",mode);return;}
    thread_t thread=THREAD_NULL;
    kern_return_t result=kernel_thread_start(worker,nullptr,&thread);
    if(result==KERN_SUCCESS)thread_deallocate(thread);
    else IOLog("Diting CPU: optional EPSS worker unavailable %d\n",result);
}
}
extern "C" unsigned diting_cpu_snapshot_text(char *out,unsigned capacity)
{
    if(!out || !capacity)return 0;
    DitingCpuFrequencySnapshot snap={};
    for(unsigned attempt=0;attempt<4;++attempt) {
        const uint32_t seq1=__atomic_load_n(&diting_cpu_frequency_diagnostic.sequence,__ATOMIC_ACQUIRE);
        if(seq1&1u)continue;
        memcpy(&snap,const_cast<const DitingCpuFrequencySnapshot *>(&diting_cpu_frequency_diagnostic),sizeof(snap));
        const uint32_t seq2=__atomic_load_n(&diting_cpu_frequency_diagnostic.sequence,__ATOMIC_ACQUIRE);
        if(seq1==seq2)break;
    }
    unsigned used=0;
    auto add=[&](const char *fmt,auto... args) {
        if(used>=capacity-1)return;
        const int n=snprintf(out+used,capacity-used,fmt,args...);
        if(n>0)used+=(unsigned)n<capacity-used?(unsigned)n:capacity-used-1;
    };
#ifdef DITING_GUEST_24B156
    const int disp=diting_power_display_on();
#else
    const int disp=1;
#endif
    add("CPU policy mode=%u disp=%d seq=%u ts_ns=%llu\n",
        snap.mode?snap.mode:DitingCpuPolicy::mode,disp,snap.sequence,(unsigned long long)snap.timestamp_ns);
    for(unsigned i=0;i<3;++i) {
        const auto &r=snap.domains[i];
        const unsigned busy=__atomic_load_n(&DitingCpuPolicy::last_busy[i],__ATOMIC_RELAXED);
        const unsigned hw_khz=(r.domain_state&255u)*19200u;
        add("domain%u CPU%u-%u live=%u req=%ukHz(idx=%u) hw=%ukHz max=%ukHz busy=%u%% limit=0x%x\n",
            i,r.first,r.count?r.first+r.count-1:r.first,r.live,
            r.request_khz[0],r.request[0],hw_khz,r.highest_khz,busy,r.limit_status);
        add("  busy at full request=%u held far below=%u\n",DitingCpuPolicy::asked[i],DitingCpuPolicy::held_back[i]);
    }
    if(&pong_main_pulls)add("main threads asked back to the X2=%u came=%u\n",pong_main_pulls[0],pong_main_pulls[1]);
    if(DitingCpuPolicy::l3)add("L3 vote=%u boot=%u top=%u kHz state=%u kHz\n",DitingCpuPolicy::l3[0x90/4],DitingCpuPolicy::l3_boot,
        DitingCpuPolicy::l3_khz[DitingCpuPolicy::l3_levels-1],(DitingCpuPolicy::l3[0x20/4]&255)*19200u);
    return used;
}
