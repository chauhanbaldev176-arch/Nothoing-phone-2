#!/usr/bin/env python3
"""Host ASan+UBSan test for DitingDisplayScale.h (SM8475 QSEED3LITE 720x1608 -> 1080x2412)."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / 'drivers/DitingPower'

SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "DitingDisplayScale.h"

using namespace DitingDisplay;

struct FakeMdp {
    uint32_t regs[0x84000 / 4]{};
    uint32_t writes = 0;
    bool reject_disallowed = true;
    uint32_t ctl_off = 0x16018;
    void set(uint32_t off, uint32_t v) { regs[off / 4] = v; }
    uint32_t get(uint32_t off) const { return regs[off / 4]; }
};

static bool fRead(void *c, Region r, uint32_t off, uint32_t *v) {
    assert(r == Mdp);
    *v = static_cast<FakeMdp *>(c)->get(off);
    return true;
}
static bool fWrite(void *c, Region r, uint32_t off, uint32_t v) {
    auto *m = static_cast<FakeMdp *>(c);
    assert(r == Mdp);
    assert(!m->reject_disallowed || Scaler::allowedOffset(m->ctl_off, off));
    m->set(off, v);
    m->writes++;
    return true;
}

static Board makeBoard() { return {0xae00000, 0xaf00000, 0xae94000, 0x84000, 0x20000, 0x400, 1}; }

static Snapshot makeSnap(bool dual) {
    Snapshot s;
    s.status = Ok;
    s.mdss = s.mdp = 0x80050000;
    s.dsiVersion = 0x20060000;
    s.dsiControl = 1;
    s.intf[0].reg[9] = 1;
    s.intf[0].reg[10] = 0x180000;
    s.intf[0].reg[13] = 100;
    s.intf[0].reg[14] = 0x80000001;
    s.ctl[0][2] = 2;
    s.ctl[0][1] = 0;
    if (!dual) {
        s.pipe[0][0] = (2412u << 16) | 1080u;
        s.pipe[0][1] = 0xb8000000u;
        s.pipe[0][2] = 4320u;
        s.pipe[0][3] = 0x000237ffu;
    } else {
        s.pipe[0][0] = (2412u << 16) | 540u;
        s.pipe[0][1] = 0xb8000000u;
        s.pipe[0][2] = 4320u;
        s.pipe[0][3] = 0x000237ffu;
        s.pipe[1][0] = (2412u << 16) | 540u;
        s.pipe[1][1] = 0xb8000000u + 2160u;
        s.pipe[1][2] = 4320u;
        s.pipe[1][3] = 0x000237ffu;
    }
    return s;
}

int main() {
    // 1. Single-pipe VIG0 (exact pong live topology: flush=0x1, qseedv3lite 0x3001)
    {
        FakeMdp m;
        m.set(0x5000 + Scaler::SsppOutSize, (2412u << 16) | 1080u);
        m.set(0x5000 + Scaler::SsppSrcSize, (2412u << 16) | 1080u);
        m.set(0x5000 + Scaler::SsppSrcImg,  (2412u << 16) | 1080u);
        m.set(0x5000 + Scaler::SsppStride0, 4320u);
        m.set(0x5000 + Scaler::QsVersion,   0x3001u);
        ScaleIo io = {{&m, fRead}, fWrite};
        Scaler sc;
        assert(sc.prepare(makeBoard(), makeSnap(false), io, 0xb8000000u, 1080, 2412, 720, 1608));
        assert(m.writes == 0); // strictly read-only prepare!
        assert(sc.pipe_count == 1 && sc.flush == 1 && sc.stride == 2880);
        assert(sc.pipes[0].step_h == 0x155555u && sc.pipes[0].step_v == 0x155555u);
        assert(sc.pipes[0].src_x == 0 && sc.pipes[0].src_w == 720 && sc.pipes[0].phase_h == 0);
        assert(sc.apply(io));
        assert(sc.phase == ScaleActive && m.get(0x5000 + Scaler::SsppStride0) == 2880u);
        assert(m.get(0x5000 + Scaler::SsppSrcSize) == ((1608u << 16) | 720u));
        assert(m.get(0x5000 + Scaler::QsPreload) == 0x03040304u);
        assert(m.get(0x5000 + Scaler::QsDstSize) == ((2412u << 16) | 1080u));
        // 0x000237ff has bit 8 (alpha / SRCC3_EN) set -> QSEED3LITE scales alpha bilinear too (bits 10 & 29).
        assert(m.get(0x5000 + Scaler::QsOpMode) == (1u | (3u << 16) | (1u << 14) | (1u << 31) | (1u << 10) | (1u << 29)));
        assert(m.get(0x16018) == 1u);
        uint32_t w0 = m.writes;
        assert(sc.apply(io) && m.writes == w0); // idempotent!
        assert(sc.restore(io));
        assert(sc.phase == ScaleOff && m.get(0x5000 + Scaler::SsppStride0) == 4320u);
        assert(m.get(0x5000 + Scaler::SsppSrcSize) == ((2412u << 16) | 1080u));
        assert(m.get(0x5000 + Scaler::QsOpMode) == 0u);
    }

    // 2. Dual-pipe VIG0+VIG1 split (540 + 540 -> 720x1608)
    {
        FakeMdp m;
        for (uint32_t b : {0x5000u, 0x7000u}) {
            m.set(b + Scaler::SsppOutSize, (2412u << 16) | 540u);
            m.set(b + Scaler::QsVersion,   0x3001u);
        }
        ScaleIo io = {{&m, fRead}, fWrite};
        Scaler sc;
        assert(sc.prepare(makeBoard(), makeSnap(true), io, 0xb8000000u, 1080, 2412, 720, 1608));
        assert(sc.pipe_count == 2 && sc.flush == 3);
        assert(sc.pipes[0].src_x == 0 && sc.pipes[0].src_w == 361);
        assert(sc.pipes[1].src_x + sc.pipes[1].src_w <= 720);
        assert(sc.apply(io) && m.get(0x16018) == 3u);
    }

    // 3. Reject DMA pipe (no QSEED3LITE), zero writes!
    {
        FakeMdp m;
        Snapshot s = makeSnap(false);
        s.pipe[0][0] = 0;
        s.pipe[4][0] = (2412u << 16) | 1080u;
        s.pipe[4][1] = 0xb8000000u;
        s.pipe[4][2] = 4320u;
        ScaleIo io = {{&m, fRead}, fWrite};
        Scaler sc;
        assert(!sc.prepare(makeBoard(), s, io, 0xb8000000u, 1080, 2412, 720, 1608));
        assert(sc.error == ScaleNotVig && m.writes == 0);
    }

    // 4. Reject mismatched aspect ratio & old QS version
    {
        FakeMdp m;
        m.set(0x5000 + Scaler::SsppOutSize, (2412u << 16) | 1080u);
        m.set(0x5000 + Scaler::QsVersion,   0x1000u);
        ScaleIo io = {{&m, fRead}, fWrite};
        Scaler sc;
        assert(!sc.prepare(makeBoard(), makeSnap(false), io, 0xb8000000u, 1080, 2412, 720, 1608));
        assert(sc.error == ScaleVersion && m.writes == 0);
        m.set(0x5000 + Scaler::QsVersion,   0x3001u);
        Scaler sc2;
        assert(!sc2.prepare(makeBoard(), makeSnap(false), io, 0xb8000000u, 1080, 2412, 720, 1280));
        assert(sc2.error == ScaleArgs && m.writes == 0);
    }

    // 5. Reject unsafe offsets in allow-list
    assert(!Scaler::allowedOffset(0x16018, 0x36000)); // INTF
    assert(!Scaler::allowedOffset(0x16018, 0x500c));  // OUT_SIZE
    assert(!Scaler::allowedOffset(0x16018, 0x25000)); // DMA0
    assert(Scaler::allowedOffset(0x16018, 0x5a20));   // QS_PRELOAD
    assert(Scaler::allowedOffset(0x16018, 0x16018));  // CTL_FLUSH

    puts("DitingDisplayScale host tests: PASS");
    return 0;
}
'''

def main():
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / 't.cpp'
        exe = Path(td) / 't'
        src.write_text(SRC)
        subprocess.run(['g++', '-std=c++17', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror',
                        '-O1', '-g', f'-I{INC}', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
