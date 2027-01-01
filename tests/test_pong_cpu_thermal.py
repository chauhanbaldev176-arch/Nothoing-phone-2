"""Run the real CPU policy worker against fake EPSS and TSENS registers. No phone I/O."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
STUBS = r'''
extern "C" int diting_battery_temp_centic(void) { return -999999; }
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int kern_return_t, wait_result_t; typedef void *thread_t;
#define THREAD_NULL nullptr
#define THREAD_CONTINUE_NULL nullptr
#define KERN_SUCCESS 0
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 2};
#define IOLog(...) ((void)0)
static uint32_t epss[3][1024], l3_regs[1024], pdmem[1024], tsens_tm[2][1024];
struct IOMemoryMap {void *p; uint64_t getVirtualAddress() {return (uint64_t)p;} void release() {}};
struct IODeviceMemory {
    IOMemoryMap m;
    static IODeviceMemory *withRange(uint64_t a, uint64_t) {
        void *p = a >= 0x17d91000 && a < 0x17d94000 ? epss[(a - 0x17d91000) / 4096] : a == 0x17d09000 ? pdmem :
                  a == 0x17d90000 ? l3_regs :
                  a == 0x0c263000 ? tsens_tm[0] : a == 0x0c265000 ? tsens_tm[1] : nullptr;
        assert(p); return new IODeviceMemory{{p}};
    }
    IOMemoryMap *map(int) {return &m;}
    void release() {}
};
static uint64_t now;
static void IOSleep(unsigned ms);
static uint64_t mach_absolute_time() {return now;}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *o) {*o = t;}
static bool PE_parse_boot_argn(const char *, void *, int) {return false;}
static int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) {return 0;}
static void thread_deallocate(thread_t) {}
static void thread_terminate(thread_t) {exit(1);}
#define event_t(p) ((void *)(p))
enum {THREAD_UNINT, NSEC_PER_MSEC};
static unsigned waiting;
static void assert_wait_timeout(void *, int, unsigned ms, int) {waiting = ms;}
static void thread_wakeup(void *) {waiting = 0;}
static void thread_block(void *) {if (waiting) IOSleep(waiting);}
static thread_t current_thread() {return nullptr;}
'''
MAIN = r'''
uint32_t pong_main_pulls[2];
extern "C" uint64_t diting_cpu_idle_mach(unsigned) {return 0;}   /* every CPU is 100% busy */
static unsigned khz(int d) {return (epss[d][(0x100 + 4 * epss[d][0x320 / 4]) / 4] & 255) * 19200;}
static void heat(int tenths) {tsens_tm[0][0xa0 / 4 + 5] = 1u << 21 | (tenths & 0xfff);}
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 1000000ull;   /* 1 ns units: thermal steps once per second */
    if (++tick == 40) {assert(khz(0) == 1804800 && khz(1) == 2496000 && khz(2) == 2995200); heat(960);}
    if (tick == 85) assert(khz(2) <= 1198080);                      /* 95 C critical floor (after 1 s thermal tick) */
    if (tick == 120) {for (int d = 0; d < 3; ++d) assert(khz(d) <= (d == 0 ? 721920 : d == 1 ? 998400 : 1198080)); tsens_tm[0][0xa0 / 4 + 5] = 0; tsens_tm[1][0xa0 / 4] = 1u << 21 | 300;}   /* the hot one goes silent */
    if (tick == (DitingCpuPolicy::mode == 2 ? 126 : 250)) {assert(khz(2) <= 1198080); heat(650);}   /* silent: held for 3 s at least */
    if (tick == 400) {assert(khz(2) > 1198080); puts("PASS"); exit(0);}  /* sensor back and cool: stepped recovery */
}
int main() {
    const unsigned top[3] = {94, 130, 156};
    for (int d = 0; d < 3; ++d) {
        epss[d][0] = 1;
        for (int i = 0; i < 40; ++i) {
            unsigned m = 16 + i * 8; if (m > top[d]) m = top[d];
            epss[d][(0x100 + 4 * i) / 4] = 1u << 30 | 4u << 16 | m;
        }
    }
    l3_regs[0] = 1; l3_regs[0x90 / 4] = 5;                          /* 16 rows, the boot loader's vote is 5 */
    for (int i = 0; i < 40; ++i) l3_regs[(0x100 + 4 * i) / 4] = 1u << 30 | (16 + (i < 16 ? i : 15) * 4);
    heat(400);
    DitingCpuPolicy::MODE;
    DitingCpuPolicy::worker(nullptr, 0);
}
'''


class CpuThermal(unittest.TestCase):
    def test_hot_sensor_lowers_both_modes(self):
        text = '\n'.join(l for l in (DEVICE / 'drivers/ArmCpu/DitingCpuPolicy.h').read_text().splitlines()
                         if not l.startswith(('#include <', '#pragma')) and 'dsb oshst' not in l)
        for mode in (1, 2):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as d:
                src, exe = Path(d, 't.cpp'), Path(d, 't')
                src.write_text(STUBS + text + MAIN.replace('MODE', f'mode={mode}'))
                subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-fsanitize=undefined', '-I',
                                str(DEVICE / 'drivers/ArmCpu'), str(src), '-o', str(exe)], check=True)
                out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=20)
                self.assertEqual(out.stdout.strip(), 'PASS', out.stderr)

    def test_touch_and_load(self):
        """A touch lifts only the fast cores, a busy domain goes straight to its cap, idle comes back down."""
        text = '\n'.join(l for l in (DEVICE / 'drivers/ArmCpu/DitingCpuPolicy.h').read_text().splitlines()
                         if not l.startswith(('#include <', '#include "../', '#pragma')) and 'dsb oshst' not in l)
        stubs = STUBS + """
extern "C" void pong_frames_note(void) {}
static bool touched; static unsigned load_pct; static uint64_t idle_time;
static int diting_power_display_on() {return 1;}
static unsigned display_hz = 60;
extern "C" unsigned pong_display_hz(void) {return display_hz;}
static unsigned display_motion; static bool coasting;
extern "C" unsigned pong_display_motion(void) {return display_motion;}
static bool diting_power_touch_recent(uint64_t us) {return touched || (coasting && us > 500000);}
"""
        body = MAIN[MAIN.index('static unsigned khz'):MAIN.index('static void IOSleep')] + """
uint32_t pong_main_pulls[2];
extern "C" uint64_t diting_cpu_idle_mach(unsigned) {return idle_time;}
static void IOSleep(unsigned ms) {
    static int tick; now += ms * 100; idle_time += ms * (100 - load_pct);
    if (++tick == 40) {assert(khz(1) < 400000 && khz(2) < 400000 && l3_regs[0x90 / 4] == 2); touched = true;}
    if (tick == 42) assert(khz(0) < 400000 && khz(1) >= 1248000 && khz(2) >= 1497600 && khz(2) < 2995200);
    if (tick == 42) {assert(l3_regs[0x90 / 4] == 5); display_hz = 115;}
    if (tick == 43) {assert(khz(0) < 400000 && khz(1) >= 1248000 && khz(2) >= 1497600 && khz(2) < 2995200); touched = false; load_pct = 5; coasting = true; display_motion = 1;}
    if (tick == 60) {assert(khz(0) < 400000 && khz(1) < 1728000 && khz(2) >= 2380800 && khz(2) < 2995200); display_motion = 2;}
    if (tick == 62) {assert(khz(0) < 400000 && khz(1) >= 1728000 && khz(2) >= 2380800 && khz(2) < 2995200); coasting = false; display_motion = 0;}   /* video stops */
    if (tick == 80) {assert(khz(2) < 400000 && l3_regs[0x90 / 4] == 2); load_pct = 95;}
    if (tick == 82) {assert(khz(0) == 1804800 && khz(1) == 2496000 && khz(2) == 2995200); puts("PASS"); exit(0);}
}
""" + MAIN[MAIN.index('int main()'):].replace('MODE', 'mode=1')
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.cpp'), Path(d, 't')
            src.write_text(stubs + text + body)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-DDITING_GUEST_24B156', '-fsanitize=undefined', '-I',
                            str(DEVICE / 'drivers/ArmCpu'), str(src), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=20)
            self.assertEqual(out.stdout.strip(), 'PASS', out.stderr)


if __name__ == '__main__':
    unittest.main()
