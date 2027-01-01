/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

namespace DitingDisplay {
// iOS frames that reached the scanout memory. A gap over 100 ms is a still screen, not a slow frame. One of 50 to 100 ms is a stall only
// between two that moved: the Clock icon alone redraws every 89 ms and was counted as ten late frames each time.
struct FrameStats {
    uint64_t last=0,activeUs=0,held=0;
    uint32_t frames=0,intervals=0,missed=0,worstUs=0,by[3]{};  // by: late frames with the GPU busy, a fast core busy, neither
    bool moving=false;
    void add(uint64_t now,unsigned hz) {
        const uint64_t gap=now-last,period=1000000/(hz?hz:60);
        if(last && gap<=50000) {
            if(held)count(held,period);
            count(gap,period);held=0;moving=true;
        } else {held=last && moving && gap<=100000?gap:0;moving=false;}
        last=now;++frames;
    }
    void count(uint64_t gap,uint64_t period) {
        ++intervals;activeUs+=gap;
        if(gap>worstUs)worstUs=uint32_t(gap);
        const uint64_t ticks=(gap+period/2)/period;
        if(ticks>1)missed+=uint32_t(ticks-1);
    }
    // Which of them worked for at least 70% of a late frame's time.
    static unsigned cause(uint64_t gap,uint64_t gpuUs,uint64_t cpuUs) {return gpuUs*10>=gap*7?0:cpuUs*10>=gap*7?1:2;}
    // Frames per second in tenths while the picture was moving.
    unsigned activeFps10() const {return activeUs?unsigned(uint64_t(intervals)*10000000/activeUs):0;}
};
// Whether the picture moves, and whether a frame of this movement came late: kept until it stands still, so the GPU clock does not
// swing within a scroll. One writer; the reader may be another thread.
struct Motion {
    uint64_t last=0,active=0;
    uint32_t late=0;
    bool add(uint64_t now,unsigned hz) {
        const uint64_t before=__atomic_exchange_n(&last,now,__ATOMIC_RELAXED),gap=now-before;
        // NamiOS PWR-02: require <50 ms inter-frame spacing so an idle 11 Hz Clock icon tick doesn't pin CPU/GPU clocks high.
        if(!before || gap>50000) {
            if(!before || gap>100000)__atomic_store_n(&late,0,__ATOMIC_RELAXED);
            return false;
        }
        __atomic_store_n(&active,now,__ATOMIC_RELAXED);
        if(hz>60 && gap*hz>=1500000)__atomic_store_n(&late,1,__ATOMIC_RELAXED);
        return __atomic_load_n(&late,__ATOMIC_RELAXED);
    }
    unsigned state(uint64_t now) const {
        const uint64_t at=__atomic_load_n(&active,__ATOMIC_RELAXED);
        return !at || now>at+100000?0:1+__atomic_load_n(&late,__ATOMIC_RELAXED);
    }
};
}
