"""pong_flip: run the real flip code against a fake display engine. The buffer being drawn is never the one being fetched, and any
failure ends with the last picture in the first buffer and no more flips. No phone I/O."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

POWER = Path(__file__).resolve().parents[1] / 'drivers/DitingPower'
STUBS = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "DitingDisplayFlip.h"
#include "DitingDisplayScale.h"
#include "DitingFrameStats.h"
using namespace DitingDisplay;
typedef bool boolean_t; typedef uint32_t ppnum_t;
#define IOLog(...) ((void)0)
#define PE_parse_boot_argn(n,p,s) (*(p)=option,true)
static unsigned option=1;static bool ram;
static bool pmap_valid_page(ppnum_t) {return ram;}
static int gate;static void *displayGate;
static void IOLockLock(void *) {assert(!gate++);}
static void IOLockUnlock(void *) {assert(!--gate);}
static uint32_t initialized=2,verifiedHz,frameHz,frames;static FrameStats frameStats;static Motion motion;
struct Solid {bool on;bool active() const {return on;}};static bool solid;static Solid solidController() {return {solid};}
static const Board board={0xae00000,0xaf00000,0xae94000,0x84000,0x20000,0x400,1};
static uint32_t mdp[0x84000/4],clocks[0x20000/4],dsi[0x100],*registers[3]={mdp,clocks,dsi};
static bool read(void *,Region r,uint32_t o,uint32_t *v) {*v=registers[r][o/4];return true;}
static uint64_t now;static uint64_t uptimeUs() {return now;}
static void diting_adreno_dcvs_kick(bool) {}
static uint64_t pong_gpu_busy_us() {return 0;}static uint64_t diting_cpu_idle_mach(unsigned) {return 0;}static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n) {*n=t;}
static void IODelay(unsigned us) {now+=us;}
typedef void *event_t;
#define THREAD_UNINT 0
#define kMicrosecondScale 1
static void vsync();
static void assert_wait_timeout(event_t,int,uint32_t us,int) {assert(!gate);now+=us;if((now/8000)!=((now-us)/8000))vsync();}
static void thread_block(int) {}
#define THREAD_CONTINUE_NULL 0
'''
MAIN = r'''
constexpr uint32_t Fb=0xb8000000,Frame=4320*2412,Ctl1=0x17018;
static uint64_t *memory;static unsigned pipe=0;static bool stalled,wrongBit;
static uint32_t live() {return mdp[(Pipe[pipe]+Flip::Live)/4];}
static void vsync() {
    if(stalled)return;
    const uint32_t bits=mdp[Ctl1/4];mdp[Ctl1/4]=0;
    for(unsigned i=0;i<8;++i)if((bits>>PipeFlushBit[i]&1) && !wrongBit)mdp[(Pipe[i]+Flip::Live)/4]=mdp[(Pipe[i]+Flip::Source)/4];
}
static void IOSleep(unsigned ms) {assert(!gate);for(;ms;--ms)if((now+=1000)%8000==0)vsync();}
static uint64_t &pixels(uint32_t at) {return memory[at/8];}
static uint64_t glass() {return pixels(live()-Fb);}
static void reset(unsigned which=0,uint32_t shift=0) {
    flip=Flip();flipGpuDrew=false;flipInFlight=false;flipPostedSlot=0;flipPostedUs=0;flipStats={};solid=stalled=wrongBit=false;verifiedHz=120;pipe=which;
    memset(mdp,0,sizeof mdp);clocks[0x9000/4]=0x80000000;clocks[0x80a4/4]=clocks[0x800c/4]=1;dsi[0]=0x20060000;dsi[1]=5;
    mdp[0]=mdp[0x1000/4]=0x80050000;mdp[0x36284/4]=1;mdp[0x36288/4]=0x180041;mdp[0x362b4/4]=0x80000001;mdp[0x170f4/4]=2;
    mdp[Pipe[which]/4]=0x096c0438;mdp[(Pipe[which]+0x14)/4]=mdp[(Pipe[which]+0xa4)/4]=Fb+shift;
}
static uint32_t gpu(uint64_t picture,bool old=false,bool settle=true) {
    const uint32_t at=old?(pong_flip_target(),0):pong_flip_target();
    if(flip.phase==FlipReady && !old) {
        const uint32_t slot=at/Flip::Bytes;
        assert(slot!=flip.shown);
        assert(!flipInFlight || slot!=flipPostedSlot);  // never the one on glass OR waiting to latch
    }
    pixels(at)=picture;pong_flip_show(at,uint64_t(memory));diting_display_presented();
    if(settle && flipInFlight) {vsync();assert(flipWaitPending(true));}
    return at;
}
static void cpu(uint64_t picture) {pixels(0)=picture;diting_display_presented();}
int main() {
    memory=static_cast<uint64_t *>(calloc(1,3*Flip::Bytes));
    assert(pong_flip_bytes(Fb,4320,Frame)==3*Flip::Bytes && flipBuffers==3 && Frame<=Flip::Bytes && 3*Flip::Bytes<=0x2b00000);
    option=0;assert(!pong_flip_bytes(Fb,4320,Frame));option=1;ram=true;assert(!pong_flip_bytes(Fb,4320,Frame));ram=false;
    assert(!pong_flip_bytes(0x9b8000000,4320,Frame) && !pong_flip_bytes(Fb,4320,Flip::Bytes+1));

    reset();verifiedHz=0;assert(!gpu(1) && flip.phase==FlipOff && glass()==1);  // not before the panel's rate is proven
    verifiedHz=120;solid=true;assert(!gpu(2) && flip.phase==FlipOff);solid=false;
    for(uint64_t n=3;n<103;++n) {
        const uint32_t at=gpu(n,false,false);
        assert(at/Flip::Bytes<3);
        if(n>=4)assert(glass()==n-1 || glass()==n);  // async: prior frame latched before new post
        now+=9000;vsync();
    }
    assert(flipWaitPending(true) && glass()==102 && pong_flip_shown()==live()-Fb);
    assert(flipStats.count==100 && flipStats.worstUs==0 && !mdp[Ctl1/4]);  // zero wait when GPU frame >= vsync!
    gpu(200);assert(live()!=Fb);cpu(201);assert(live()==Fb && glass()==201);cpu(202);assert(flipStats.count==102 && glass()==202);
    gpu(203);assert(glass()==203 && live()!=Fb);

    // the display stops taking addresses with the second buffer on the glass, then with the first: no more flips, right picture afterwards
    stalled=true;gpu(204,false,false);assert(!flipWaitPending(true) && flip.phase==FlipFailed && flip.error==FlipLate);stalled=false;vsync();assert(live()==Fb && glass()==204);
    assert(!gpu(205) && glass()==205 && live()==Fb);
    reset();stalled=true;gpu(210,false,false);assert(!flipWaitPending(true) && flip.phase==FlipFailed && glass()==210);vsync();stalled=false;vsync();assert(live()==Fb && glass()==210);
    // the flush is taken but the address is not
    reset();wrongBit=true;gpu(220,false,false);assert(!flipWaitPending(true) && flip.error==FlipLate && live()==Fb && glass()==220 && !gpu(221) && glass()==221);
    // the first request to go back is lost: the next frame asks again
    reset();gpu(230);wrongBit=true;gpu(231,false,false);assert(!flipWaitPending(true) && flip.phase==FlipFailed && live()!=Fb);wrongBit=false;gpu(232);vsync();assert(live()==Fb && glass()==232);
    // a plugin that cannot flip draws in the first buffer, which is the one shown
    reset();gpu(240,true);assert(flip.error==FlipPlugin && live()==Fb && glass()==240 && !flipStats.count);
    // somebody else moved the pipe; display off; another flush under way
    reset();gpu(250);mdp[(Pipe[0]+0x14)/4]=Fb;gpu(251);assert(flip.error==FlipChanged);vsync();assert(glass()==251);
    reset();gpu(260);clocks[0x9000/4]=0;gpu(261);assert(flip.error==FlipDisplay);clocks[0x9000/4]=0x80000000;gpu(262);vsync();assert(live()==Fb && glass()==262);
    reset();mdp[Ctl1/4]=8;assert(!gpu(270) && flip.error==FlipBusy);
    // a DMA pipe, the right half of a split picture, and no pipe at all
    reset(5);gpu(280);assert(flip.flush==1u<<12 && glass()==280);
    reset(1,2160);mdp[Pipe[0]/4]=1;mdp[0x5014/4]=mdp[0x50a4/4]=Fb;gpu(290);assert(flip.flush==3 && live()==Fb+Flip::Bytes+2160 && mdp[0x50a4/4]==Fb+Flip::Bytes);
    reset();mdp[0x50a4/4]=0;assert(!gpu(300) && flip.error==FlipNoPipe);
    puts("PASS");
}
'''


class Flip(unittest.TestCase):
    def test_flip(self):
        text = (POWER / 'DitingDisplayTiming.cpp').read_text()

        def part(first, last):
            return text[text.index(first):text.index(last)]
        code = (part('static Flip flip;', 'static uint64_t uptimeUs()') + part('static bool flipWrite(', '}\n\nextern "C" {\nDitingDisplay::CopyDiagnostic')
                + part('// pong_flip=1: how much', '// The backlight work loop calls this only after'))
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 't.cpp'
            source.write_text(STUBS + re.sub(r'__asm__ volatile\("dsb[^;]*;', '', code) + MAIN)
            subprocess.run(['clang++-21', '-std=c++17', '-fsanitize=address,undefined', '-I', str(POWER), str(source), '-o', tmp + '/t'], check=True)
            out = subprocess.run([tmp + '/t'], capture_output=True, text=True, timeout=60)
            self.assertEqual(out.stdout.strip(), 'PASS', out.stderr)


if __name__ == '__main__':
    unittest.main()
