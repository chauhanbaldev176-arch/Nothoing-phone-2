"""pong battery codec: wire IDs, units and current sign from NothingOSS sm8475 and this phone's uevent. No phone I/O."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
C = r'''
#include <assert.h>
#include <string.h>
#include "DitingBattmgr.h"
#include "DitingBatteryState.h"
static void p32(uint8_t *p, uint32_t v) {for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i);}
static uint32_t g32(const uint8_t *p) {return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;}
int main(void) {
    /* The firmware's own table. Anything not listed (13 TECHNOLOGY, 18 MODEL_NAME, ...) must never be asked for. */
    static const int32_t batt[21] = {[0] = 1, [2] = 1, [3] = 3, [4] = 8200, [7] = 4360000, [9] = 1317000,
        [10] = 1000000, [12] = 3800, [14] = 3156000, [15] = 1192, [16] = 4600000, [17] = 3853000, [19] = 1800, [20] = -1};
    static const char asked[21] = {[0] = 1, [2] = 1, [3] = 1, [4] = 1, [7] = 1, [9] = 1, [10] = 1, [12] = 1,
        [14] = 1, [15] = 1, [16] = 1, [17] = 1, [19] = 1, [20] = 1};
    static const int32_t usb[12] = {[0] = 1, [1] = 5000000, [3] = 1603000, [4] = 3000000, [5] = 2000000, [6] = 6, [7] = 6, [11] = 6};
    ShengBattmgr b; ShengBatterySnapshot s; uint8_t q[24], r[24];
    sheng_battmgr_init(&b);
    sheng_battmgr_refresh(&b, 1);
    while (sheng_battmgr_next(&b, q)) {
        const uint32_t op = g32(q + 8), id = g32(q + 16);
        assert(op == 0x30 ? id < 21 && asked[id] : op == 0x32 && id < 12);
        memcpy(r, q, 12); p32(r + 12, id); p32(r + 16, (uint32_t)(op == 0x30 ? batt[id] : usb[id])); p32(r + 20, 0);
        sheng_battmgr_receive(&b, r, 24);
    }
    sheng_battmgr_snapshot(&b, &s);
    assert(s.temperature_valid && s.temperature == 3800);
    assert(s.current_ma == 1317 && s.charging && !s.critical);
    assert(s.raw_mah == 3156 && s.full_mah == 3853 && s.design_mah == 4600 && s.cycles == 1192);
    assert(s.time_to_full_min == 30 && s.time_to_empty_min == -1);
    /* iOS is told of the first sample, of a change, and once a minute; not of a new voltage. */
    DitingBatteryReport r2 = {0};
    assert(diting_battery_report_due(&r2, &s, 0, 7, 100));
    s.voltage_mv += 5; s.current_ma -= 9; s.sample_cycle++;
    assert(!diting_battery_report_due(&r2, &s, 0, 7, 105) && !diting_battery_report_due(&r2, &s, 0, 7, 159));
    assert(diting_battery_report_due(&r2, &s, 0, 7, 160));
    s.percent--;
    assert(diting_battery_report_due(&r2, &s, 0, 7, 161));
    s.external = s.charging = 0;
    assert(diting_battery_report_due(&r2, &s, 0, 7, 162) && diting_battery_report_due(&r2, &s, 1, 7, 163));
    return 0;
}
'''


class PongBattery(unittest.TestCase):
    def test_ids_units_sign(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.c'), Path(d, 't')
            src.write_text(C)
            power = DEVICE / 'drivers/DitingPower'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(power), str(src),
                            str(power / 'DitingBattmgr.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_firmware_keeps_charging_policy(self):
        self.assertNotIn('"diting_charger_ctl"', (DEVICE / 'drivers/DitingPower/DitingBattery.cpp').read_text())

    def test_has_a_field_statistics_channel(self):
        """analyticsd aborts once a day when no driver has a channel in the field category."""
        self.assertIn('kIOReportCategoryField', (DEVICE / 'drivers/DitingPower/DitingBattery.cpp').read_text())


if __name__ == '__main__':
    unittest.main()
