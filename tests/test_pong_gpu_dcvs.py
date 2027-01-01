"""Run the real GPU scaling worker against fake TSENS, busy counter and GMU. No phone I/O."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ADRENO = Path(__file__).resolve().parents[1] / 'drivers/DitingAdreno'
STUBS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "DitingAdrenoPower.h"
#include "DitingAdrenoPowerProfile.h"
typedef int wait_result_t;
#define THREAD_CONTINUE_NULL nullptr
#define IOLog(...) ((void)0)
enum {GEN7_GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H, GEN7_GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L,
      GEN7_GMU_CX_GMU_POWER_COUNTER_SELECT_0, GEN7_GPU_GMU_AO_GPU_CX_BUSY_MASK, GEN7_GMU_CX_GMU_POWER_COUNTER_ENABLE};
enum DitingGpuStatus {DitingGpuSuccess, DitingGpuIo};
struct DitingGpuPowerResult {uint32_t firmware_error;};
static struct {int unused;} gmu;
static struct {uintptr_t cpu;} tsens = {1};
static void *gmu_hfi_lock;
static uint32_t native_adreno_ib_log_count, sensor[2];
static unsigned diagnostics_power_level = 10, dcvs_top, dcvs_thermal_cap;
static unsigned dcvs_enabled = 1, dcvs_busy_pct, dcvs_transitions, dcvs_errors, dcvs_last_submits;
static uint64_t now, xo;
static unsigned busy, frames = 1, level = 10, votes, memory, requests;
static unsigned display_hz = 60;
extern "C" unsigned pong_display_hz(void) {return display_hz;}
static unsigned motion;
extern "C" unsigned pong_display_motion(void) {return motion;}
static bool display = true, touch, fail, memory_fail, stopped;
static void IOSleep(unsigned);
static void IODelay(unsigned) {}
static void IOLockLock(void *) {}
static void IOLockUnlock(void *) {}
static void *current_thread() {return nullptr;}
static void thread_terminate(void *) {}
enum {THREAD_UNINT, NSEC_PER_USEC};
typedef void *event_t;
static unsigned waiting;
static void assert_wait_timeout(event_t, int, uint32_t us, int) {waiting = us;}
static void thread_wakeup(event_t) {waiting = 0;}
static void thread_block(void *) {const unsigned us = waiting; waiting = 0; if (us) IOSleep(us / 1000);}
static uint64_t microseconds() {return now;}
static bool dead; static unsigned restarts, recovers;
static bool recover_ok;
extern "C" bool pong_gpu_dead(void) {return dead;}
extern "C" bool pong_gpu_try_recover(void) {++recovers; if (recover_ok) {dead = false; return true;} return false;}
static void pong_gpu_restart() {++restarts;}
static int diting_power_display_on() {return display;}
static unsigned diting_cpu_thermal_pct() {return 100;}
static bool coasting;
static bool diting_power_touch_recent(uint64_t us) {return touch || (coasting && us >= 500000);}
static bool diting_memory_bandwidth_set_profile(unsigned p) {++requests; memory = p; return !memory_fail;}
static void DitingAdrenoCpStop() {stopped = true;}
template<class M> static uint32_t rd(const M &, size_t at) {assert(at == 0xd8 || at == 0xdc); return sensor[(at - 0xd8) / 4];}
static int cp_read(void *, uint32_t r, uint32_t *v) {*v = r == 0 ? xo >> 32 : r == 1 ? uint32_t(xo) : 0; return 0;}
static int cp_write(void *, uint32_t, uint32_t) {return 0;}
static DitingGpuStatus DitingAdrenoGmuSetPowerLevel(void *, unsigned gpu, unsigned bus, DitingGpuPowerResult *) {
    ++votes;
    if (fail) return DitingGpuIo;
    level = 13 - gpu; assert(level < 13 && bus == DitingAdrenoPowerLevels[level].bus);
    return DitingGpuSuccess;
}
'''
HEAT = '''
static void heat(int a, int b) {sensor[0] = 1u << 21 | (a & 0xfff); sensor[1] = 1u << 21 | (b & 0xfff);}
'''
MAIN = HEAT + r'''
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 1000; xo += ms * 19200ull * busy / 100; native_adreno_ib_log_count += frames;
    switch (++tick) {
    case 20: assert(level == 7); frames = 8; memory_fail = true; requests = 0; break;               /* active frames hold level 7 at 60 Hz */
    case 82: assert(requests == 1); memory_fail = false; break;     /* one retry a second (62 ticks at 16 ms = 992 ms) */
    case 86: assert(level == 7); touch = true; break;
    case 88: assert(level == 5); display_hz = 120; break;
    case 89: assert(level == 0); touch = false; display_hz = 60; break;
    case 100: assert(level == 5 || level == 7); busy = 100; break;
    case 150: assert(level == 0 && memory == 3); heat(400, 860); break;     /* either sensor counts (85 C trip) */
    case 220: assert(level >= 1); heat(400, 800); break;                /* 1 s tick stepped down; hold in 78-85 C */
    case 290: assert(level >= 1); heat(400, 750); break;               /* below 78 C steps back up */
    case 360: assert(level == 0); heat(960, 400); break;           /* 95 C critical floor */
    case 430: assert(level == 12); heat(400, 400); break;
    case 460: sensor[1] = 0; break;                                /* one sensor goes silent */
    case 530: assert(level >= 10); break;
    case 550: display = false; break;
    case 551: assert(level == 12 && memory == 0); display = true; break;
    case 570: heat(400, 400); break;
    case 600: sensor[0] = sensor[1] = ~0u; break;                  /* a dead bus is not cold */
    case 670: assert(level >= 10); heat(400, 400); break;
    case 700: dcvs_top = 7; break;
    case 715: assert(level >= 7); fail = true; dcvs_top = 0; votes = 0; break;
    case 740: assert(!stopped); heat(951, 400); break;             /* no more votes: stop when hot */
    case 850: abort();
    }
}
int main() {heat(400, 400); dcvs_worker(nullptr, 0); assert(stopped && votes == 1); puts("PASS");}
'''

# A touch or a submission raises a slow clock at once, never past the thermal limit and only with the display on.
KICK = r'''
static void IOSleep(unsigned ms) {
    static int tick; static uint64_t start;
    if (++tick != 7) {now += ms * 1000; xo += ms * 192ull * busy;}
    switch (tick) {
    case 1: frames = 0; break;
    case 7: assert(level == 12 && ms == 16); start = now; now += 3000; diting_adreno_dcvs_kick(false); break;
    case 8: assert(level == 10 && now == start + 16000 && ms == 13); now -= 10000; dcvs_kicked = 0; touch = true; diting_adreno_dcvs_kick(true); break;
    case 9: assert(level == 5 && ms == 10); touch = false; break;
    case 19: assert(level == 12); touch = true; dcvs_thermal_cap = 9; now -= 10000; diting_adreno_dcvs_kick(true); break;
    case 20: assert(level == 9 && dcvs_thermal_cap == 9); touch = false; break;
    case 30: assert(level == 12); votes = 0; display = false; now -= 10000; touch = true; diting_adreno_dcvs_kick(true); break;
    case 31: assert(!votes && level == 12); display = true; fail = true; break;
    case 32: heat(951, 400); break;
    case 120: abort();
    }
}
int main() {heat(400, 400); dcvs_worker(nullptr, 0); assert(stopped); puts("PASS");}
'''

# A coasting scroll keeps the touch level; late frames mean full speed until the picture stands still, below the thermal limit only.
MOTION = r'''
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 1000; xo += ms * 192ull * busy; ++native_adreno_ib_log_count;
    switch (++tick) {
    case 5: assert(level == 7); display_hz = 120; motion = 2; break;       /* a video: nobody touched */
    case 10: assert(level == 0); coasting = true; motion = 1; break;
    case 12: assert(level == 0); busy = 30; motion = 2; now -= 10000; diting_adreno_dcvs_kick(false); break;
    case 13: assert(level == 0); break;                             /* at once, and at 30 % load */
    case 40: assert(level == 0); heat(955, 400); break;
    case 110: assert(level > 3); heat(400, 400); break;
    case 125: motion = 0; break;
    case 140: coasting = false; break;           /* an app opening: still drawing, soon after the touch */
    case 170: assert(level >= 4); exit(puts("PASS") < 0);
    }
}
int main() {heat(400, 400); dcvs_worker(nullptr, 0);}
'''

# A dead GPU whose recovery fails: one restart, 10 s later.
DEAD = r'''
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 1000;
    switch (++tick) {
    case 20: assert(!restarts && !recovers); dead = true; break;
    case 620: assert(!restarts && recovers >= 1); break;
    case 660: assert(restarts == 1); break;
    case 1000: assert(restarts == 1); exit(puts("PASS") < 0);
    }
}
int main() {heat(400, 400); dcvs_worker(nullptr, 0);}
'''

# A dead GPU whose recovery succeeds: no restart.
RECOVER = r'''
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 1000;
    switch (++tick) {
    case 20: recover_ok = true; dead = true; break;
    case 25: assert(!dead && recovers == 1 && !restarts); exit(puts("PASS") < 0);
    }
}
int main() {heat(400, 400); dcvs_worker(nullptr, 0);}
'''


class GpuDcvs(unittest.TestCase):
    def run_worker(self, script):
        text = (ADRENO / 'DitingAdrenoPlatform.cpp').read_text()
        worker = text[text.index('static bool read_gmu_xo_busy'):text.index('// Reads only. GPUCC is touched')]
        kick = text[text.index('extern "C" void diting_adreno_dcvs_kick'):text.index('extern "C" unsigned diting_gpu_snapshot_text')]
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.cpp'), Path(d, 't')
            src.write_text(STUBS + worker + kick + script)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-fsanitize=undefined', '-I', str(ADRENO),
                            str(src), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=20)
            self.assertEqual(out.stdout.strip(), 'PASS', out.stderr)

    def test_worker(self):
        self.run_worker(MAIN)

    def test_kick(self):
        self.run_worker(HEAT + KICK)

    def test_dead(self):
        self.run_worker(HEAT + DEAD)

    def test_recover(self):
        self.run_worker(HEAT + RECOVER)

    def test_motion(self):
        self.run_worker(HEAT + MOTION)


if __name__ == '__main__':
    unittest.main()
