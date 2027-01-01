"""pong_hz: only the vendor's own bytes go to the panel, the measured rate decides, and a failure puts the old mode back."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
FDT = Path.home() / 'hakios/work/phone-facts/fdt.dts'
SOURCE = r'''
#include <cassert>
#include <cstring>
#include <vector>
#include "DitingPanelMode.h"
#include "DitingPanelTear.h"
#include "DitingFrameStats.h"
using Bytes=std::vector<uint8_t>;
static Bytes blob(unsigned hz) {
    using namespace DitingPanel::DtStreams;
    if(hz==60)return Bytes(NT37705_60Hz,NT37705_60Hz+sizeof NT37705_60Hz);
    if(hz==90)return Bytes(NT37705_90Hz,NT37705_90Hz+sizeof NT37705_90Hz);
    return Bytes(NT37705_120Hz,NT37705_120Hz+sizeof NT37705_120Hz);
}
static Bytes payload(const Bytes &b) {  // the DCS bytes of a DT stream
    Bytes out;
    for(size_t at=0;at<b.size();) {const unsigned n=b[at+5]*256+b[at+6];out.insert(out.end(),&b[at+7],&b[at+7]+n);at+=7+n;}
    return out;
}
namespace panel {
using namespace DitingBrightness;
struct Panel {
    uint32_t r[256]{};std::vector<uint32_t> fifo;Bytes sent;
    uint32_t mode=0x30,power=0x9c,frames=7;double rate60=60.9,rate120=121.8,fraction=0;bool stuck=false;unsigned tear=0;
    Panel() {r[Control/4]=3;}
    double rate() const {return mode==0 && !stuck?rate120:mode==1?91.3:rate60;}
    static uint32_t read(void *c,uint32_t o) {return static_cast<Panel *>(c)->r[o/4];}
    static void write(void *c,uint32_t o,uint32_t v) {
        Panel &p=*static_cast<Panel *>(c);
        if(o==InterruptControl) {p.r[o/4]&=~(v&(DmaDone|BtaDone));return;}
        p.r[o/4]=v;
        if(o==PatternData)p.fifo.push_back(v);
        if(o==FifoReset && v)p.fifo.clear();
        if(o==DmaTrigger)p.run();
    }
    void run() {
        const unsigned words=r[DmaLength/4]/4,type=(fifo[0]>>16)&0x3f,reg=fifo[0]&255;bool query=false;
        assert(r[DmaControl/4]&(1u<<26));  // low-power mode for every pong command
        if(type==6) {
            query=true;assert(reg==0x0a || reg==0x2f);
            r[ReadControl/4]=4u<<16;r[ReadData0/4]=0x21000000u|(reg==0x0a?power:mode)<<16;
        } else if(type!=0x37)for(unsigned at=0;at<words;) {
            const uint32_t h=fifo[at++];Bytes b;
            if(((h>>16)&0x3f)==0x15)b={uint8_t(h),uint8_t(h>>8)};
            else for(unsigned n=h&0xffff,i=0;i<n;++i) {b.push_back(uint8_t(fifo[at]>>8*(i%4)));if(i%4==3 || i+1==n)++at;}
            sent.insert(sent.end(),b.begin(),b.end());
            if(b[0]==0x2f)mode=b[1];
        }
        r[InterruptControl/4]|=DmaDone|(query?BtaDone:0u);
    }
};
static bool tearing(void *c,unsigned hz) {static_cast<Panel *>(c)->tear=hz;return true;}
static bool counted(void *c,uint32_t *n) {*n=static_cast<Panel *>(c)->frames;return true;}
static DitingPanel::Diagnostic run(Panel &p,unsigned hz) {
    Command command;DitingPanel::Mode mode;const Io io={&p,Panel::read,Panel::write,[](void *,unsigned){}};
    command.initialize(io);
    mode.initialize(command,io,{&p,tearing,counted},{1,0x37705,110000,1080,2412,1});
    uint64_t now=5000000000ull;assert(mode.start(hz,now));
    for(unsigned i=0;mode.active();++i) {
        assert(i<5000);const unsigned ms=mode.step(now);if(!mode.active())break;
        now+=ms*1000000ull;p.fraction+=p.rate()*ms/1000;
        while(p.fraction>=1){p.fraction-=1;++p.frames;}
    }
    return mode.diagnostic();
}
}
using panel::Panel;using panel::run;
using namespace DitingDisplay;
static uint32_t mdp[0x84000/4],clocks[0x20000/4],dsi[0x100];static unsigned mdpWrites;
static bool rd(void *,Region r,uint32_t o,uint32_t *v) {*v=(r==Mdp?mdp:r==Clocks?clocks:dsi)[o/4];return true;}
static bool wr(void *,Region r,uint32_t o,uint32_t v) {
    assert(r==Mdp && (o==0x36288 || o==0x362b4 || o==0x36290 || o==0x1418 || o==0x1348));++mdpWrites;mdp[o/4]=v;return true;
}
int main() {
    {Panel p;const auto d=run(p,120);assert(d.stage==6 && !d.error && p.mode==0 && p.tear==120 && p.sent==payload(blob(120)) && d.frames>=120);}
    {Panel p;const auto d=run(p,90);assert(d.stage==6 && p.mode==1 && p.sent==payload(blob(90)));}
    {Panel p;p.mode=0;const auto d=run(p,60);assert(d.stage==6 && p.mode==0x30 && p.sent==payload(blob(60)));}
    {Panel p;p.mode=0;const auto d=run(p,120);assert(d.stage==6 && !d.error && p.sent.empty());}
    {   // the panel takes the bytes but the glass stays at 60: the 60 Hz bytes go back
        Panel p;p.stuck=true;const auto d=run(p,120);Bytes both=payload(blob(120)),back=payload(blob(60));both.insert(both.end(),back.begin(),back.end());
        assert(d.stage==8 && d.error==15 && d.restored && p.mode==0x30 && p.tear==60 && p.sent==both);
    }
    {Panel p;p.power=0x08;const auto d=run(p,120);assert(d.stage==8 && d.error==5 && p.sent.empty() && !p.tear);}
    {Panel p;p.mode=0x55;const auto d=run(p,120);assert(d.stage==8 && d.error==6 && p.sent.empty() && !p.tear);}

    const Board b={0xae00000,0xaf00000,0xae94000,0x84000,0x20000,0x400,1};const Io io={nullptr,rd};
    clocks[0x9000/4]=0x80000000;clocks[0x80a4/4]=clocks[0x800c/4]=1;dsi[0]=0x20060000;dsi[1]=5;
    mdp[0]=mdp[0x1000/4]=0x80050000;mdp[0x36284/4]=1;mdp[0x36288/4]=0x180082;mdp[0x362b4/4]=0x8000003c;mdp[0x170f4/4]=2;
    mdp[0x5000/4]=0x096c0438;mdp[0x5014/4]=0xb8000000;  // one pipe for the whole picture, routed through the second CTL
    Snapshot s=capture(b,io,true);assert(!refreshMismatch(b,s) && !matchesConsole(b,s));
    RefreshDiagnostic d;assert(Refresh({io,wr,[](void *,unsigned){}},d).run(b,s) && mdp[0x362b4/4]==0x80000001 && mdp[0x36288/4]==0x180082);
    PanelTearDiagnostic t;s=capture(b,io,true);assert(PanelTear({io,wr,[](void *,unsigned){}},t).run(b,s,120) && mdp[0x36288/4]==0x180041);
    mdp[0x362b4/4]=0;mdpWrites=0;s=capture(b,io,true);RefreshDiagnostic n;
    assert(refreshMismatch(b,s)==1u<<6 && !Refresh({io,wr,[](void *,unsigned){}},n).run(b,s) && !mdpWrites);

    FrameStats f;uint64_t at=1000000;
    for(unsigned i=0;i<10;++i)f.add(at+=8333,120);
    f.add(at+=16667,120);f.add(at+=5000000,120);  // one late frame, then a still screen
    assert(f.frames==12 && f.intervals==10 && f.missed==1 && f.worstUs==16667 && f.activeFps10()==1090);
    {   // the Clock icon alone is not motion; a stall inside a movement is
        FrameStats c;uint64_t t=1000000;for(unsigned i=0;i<20;++i)c.add(t+=89000,120);assert(!c.intervals && !c.missed);
        for(unsigned i=0;i<3;++i)c.add(t+=8333,120);
        c.add(t+=70000,120);assert(c.missed==0);c.add(t+=8333,120);assert(c.missed==7 && c.worstUs==70000 && c.intervals==5);
        c.add(t+=89000,120);c.add(t+=89000,120);c.add(t+=8333,120);assert(c.missed==7);
        assert(FrameStats::cause(16000,12000,16000)==0 && FrameStats::cause(16000,3000,12000)==1 && FrameStats::cause(16000,3000,9000)==2);
    }
    Motion m;at=1000000;
    assert(DitingPanel::rateMatches(120,113,1000000) && !DitingPanel::rateMatches(120,98,1000000) && !DitingPanel::rateMatches(120,144,1000000));
    assert(!m.state(at) && !m.add(at,120) && !m.state(at));  // one frame alone is not motion yet
    for(unsigned i=0;i<10;++i)assert(!m.add(at+=8333,120));
    assert(m.add(at+=16667,120) && m.add(at+=8333,120) && m.state(at+99999)==2);  // kept for the whole movement
    assert(!m.state(at+100001) && !m.add(at+=200000,120) && !m.add(at+=16667,60) && m.state(at)==1);
    assert(DitingPanel::rateMatches(120,122,1000000) && !DitingPanel::rateMatches(120,61,1000000) && !DitingPanel::rateMatches(120,0,0));
    // The rate iOS is told is the glass's own: 115 pictures in the 1.0003 s of run hz-1, not the nominal 120.
    assert(DitingPanel::measuredHz(115,1000300)==115 && DitingPanel::measuredHz(0,0)==0);
}
'''


class PanelRate(unittest.TestCase):
    def test_switch_check_and_rollback(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 't.cpp'
            source.write_text(SOURCE)
            subprocess.run(['clang++-21', '-std=c++17', '-fsanitize=address,undefined', '-I', str(DEVICE / 'drivers/DitingPower'),
                            str(source), '-o', tmp + '/t'], check=True)
            subprocess.run([tmp + '/t'], check=True)

    @unittest.skipUnless(FDT.is_file(), 'needs the phone\'s device tree')
    def test_bytes_are_the_vendors(self):
        node = FDT.read_text().split('qcom,mdss_dsi_nt37705_visionox_amoled_120hz_cmd {', 1)[1]
        streams = (DEVICE / 'drivers/DitingPower/DitingPanelStreams.h').read_text()
        for timing, hz in ((0, 120), (1, 90), (2, 60)):
            body = node.split(f'timing@{timing} {{', 1)[1].split('};', 1)[0]
            self.assertIn(f'qcom,mdss-dsi-panel-framerate = <0x{hz:02x}>', body)
            vendor = bytes.fromhex(re.search(r'qcom,mdss-dsi-timing-switch-command = \[([^\]]*)\]', body)[1])
            ours = re.search(rf'NT37705_{hz}Hz\[\d+\] = \{{(.*?)\}};', streams, re.S)[1]
            self.assertEqual(bytes(int(x, 16) for x in re.findall(r'0x(\w\w)', ours)), vendor)


if __name__ == '__main__':
    unittest.main()
