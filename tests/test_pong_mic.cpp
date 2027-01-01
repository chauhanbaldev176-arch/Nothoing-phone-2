// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongMic.h against a small model of the SoundWire master, the codec behind it and the macros: the path comes up muted with the
// device's values, and after stop() there is no bias, no clock and the codec is in reset, whichever register access went wrong.
#include "../drivers/PongAudio/PongMic.h"
#include <assert.h>
#include <map>
#include <stdio.h>

struct Model {
    std::map<unsigned, unsigned> regs[PongMicBanks], codec;
    unsigned accesses = 0, failAt = 0, irq = 0, bank = 0, fifo = 0, waits = 0;
    bool inReset = true, linked = false, haveReply = false, biasWithoutClock = false;
    bool broken() {return failAt && accesses >= failAt;}
    unsigned read(PongMicBank b, unsigned o) {
        ++accesses;
        if (broken() && b == PongMicSwr) return o == 0x1090 ? 0 : 0x1000;  // the bus stops answering; macros still do
        assert(o < kPongMicWindows[b].bytes && !(o & 3));
        if (b == PongMicSwr) switch (o) {
            case 0: return version;
            case 0x14: return linked;
            case 0x1090: return linked && !inReset ? 1u << 4 : 0;   // device 2
            case 0x540: return 0x01170223;
            case 0x544: return 0x0d;
            case 0x200: return irq;
            case 0x328: return haveReply ? 1u << 16 : 0;
            case 0x334: haveReply = false; return fifo;
            case 0x104c: return bank;
            case 0x1274: return 0;
        }
        return regs[b][o];
    }
    void write(PongMicBank b, unsigned o, unsigned v) {
        ++accesses;
        assert(o < kPongMicWindows[b].bytes && !(o & 3));
        if (b == PongMicSwr) switch (o) {
            case 0x208: irq &= ~v; return;
            case 4: if ((v & 3) == 3 && !linked) irq |= 8; linked = (v & 3) == 3; break;
            case 0x320: if (!inReset) {haveReply = true; fifo = (v >> 8 & 0xf00) | codec[v & 0xffff];} return;
            case 0x31c:
                if ((v >> 20 & 15) == 15) {irq |= 0x100000; bank = (v & 0xffff) == 0x70; codec[0x44] = bank << 6; assert(!bank || v >> 24 == 0x0f);}
                else {codec[v & 0xffff] = v >> 24; if ((v & 0xffff) == 0x3022 && (v >> 30)) biasWithoutClock |= !(codec[0x3408] & 0x10);}
                return;
            case 8: bank = 0; return;
        }
        regs[b][o] = v;
    }
    void codecReset(bool on) {inReset = on; if (on) codec.clear();}
    void delay(unsigned us) {assert(++waits < 100000 && us <= 10000);}
    unsigned version = 0x01070000;
    void off() {
        assert(inReset);
        assert(!(regs[PongMicTx][0x400] & 0x20) && !(regs[PongMicTx][0] & 1) && !(regs[PongMicTx][4] & 1));
        assert(!(regs[PongMicVa][0] & 1) && !(regs[PongMicVa][4] & 3) && !(regs[PongMicVa][8] & 3) && !(regs[PongMicVa][0x80] & 2));
        assert(!linked && !bank);
    }
};

int main() {
    Model m;
    m.regs[PongMicLpi][0] = 5;
    PongMic<Model> mic(m);
    unsigned total = 0;
    for (int round = 0; round < 2; ++round) {
        assert(mic.start() && mic.slot == 2 && !m.biasWithoutClock);
        assert((m.regs[PongMicTx][0x400] & 0x3f) == 0x34);                       // 48 kHz, clocked, still muted
        assert(m.codec[0x3022] == 0x40 + 35 && m.codec[0x300e] == 14 && m.codec[0x130] == 1 && m.codec[0x138] == 1 && m.bank == 1);
        assert(m.regs[PongMicSwr][0x1264] == 0x01000001 && m.regs[PongMicLpi][0] == 4 && m.regs[PongMicLpi][0xe000] == 6);
        assert(mic.unmute() && (m.regs[PongMicTx][0x400] & 0x3f) == 0x24 && !(m.regs[PongMicTx][0x404] & 0x60));
        if (!round) total = m.accesses;
        assert(mic.stop() && m.regs[PongMicLpi][0] == 5);
        m.off();
    }
    for (unsigned at = 1; at < total; ++at) {
        Model bad;
        bad.failAt = at;
        PongMic<Model> broken(bad);
        const bool on = broken.start() && broken.unmute();
        assert(!on || at > total - 20);
        bad.failAt = 0;
        broken.stop();
        bad.off();
    }
    Model other;
    other.version = 0x02000000;
    PongMic<Model> wrong(other);
    assert(!wrong.start() && other.regs[PongMicSwr].empty() && other.regs[PongMicLpi].empty());
    wrong.stop();
    other.off();
    Model used;                                                                 // somebody else's clock: hands off
    used.regs[PongMicVa][0] = 1;
    PongMic<Model> second(used);
    assert(!second.start() && !second.clocked && second.stop() && used.regs[PongMicVa][0] == 1);
    puts("OK");
}
