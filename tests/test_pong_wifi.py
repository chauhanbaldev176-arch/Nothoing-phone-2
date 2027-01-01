#!/usr/bin/env python3
"""Host tests for pong's Wi-Fi: protocol layouts, board data choice, station address, board profile.

Run: python3 tests/test_pong_wifi.py -v
The profile test needs work/phone-facts/fdt.dtb and the source tests need build/wifi-src; they skip without them.
The protocol harness is diting's (tests/test_diting_wifi_ios27.py).
"""
import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from pong_wifi_inputs import wifi_inputs_header
from pong_wifi_power_contract import select_power_inputs


def outside(relative):
    """A file next to the repo (hakios/pong-ios27) or one level up (hakios/agents/network)."""
    for base in ROOT.parents[:2]:
        if (base / relative).exists():
            return base / relative
    raise unittest.SkipTest('missing ' + relative)


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), ROOT / 'scripts' / (name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(source, *flags, args=()):
    with tempfile.TemporaryDirectory() as tmp:
        path, exe = Path(tmp) / 'test.cpp', Path(tmp) / 'test'
        path.write_text(source)
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'drivers/DitingWifi'),
                        *flags, str(path), '-o', str(exe)], check=True)
        return subprocess.run([str(exe), *args], check=True, capture_output=True, text=True).stdout


PROTOCOL = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DitingWifiProtocol27.h"

static void test_caps(void) {
    uint8_t caps[23];
    diting_wifi_caps_fill(caps, sizeof(caps));
    const unsigned required[] = {2, 3, 6, 9, 10, 14, 17, 19, 22, 46};
    for (unsigned b : required) {
        assert((caps[b / 8] & (1u << (b % 8))) != 0);
    }
    for (size_t i = 6; i < sizeof(caps); ++i) {
        assert(caps[i] == 0);
    }
}

static void test_scan_multiple(void) {
    uint8_t req[DITING_WIFI_SCAN_MULTIPLE_BYTES];
    memset(req, 0, sizeof(req));
    uint32_t count = 2;
    memcpy(req + DITING_WIFI_SCAN_SSID_COUNT, &count, 4);
    // Entry 0: named SSID "TestAP"
    uint32_t ver = 1, len = 6;
    memcpy(req + DITING_WIFI_SCAN_SSIDS + 0, &ver, 4);
    memcpy(req + DITING_WIFI_SCAN_SSIDS + 4, &len, 4);
    memcpy(req + DITING_WIFI_SCAN_SSIDS + 8, "TestAP", 6);
    // Entry 1: wildcard (length 0)
    memcpy(req + DITING_WIFI_SCAN_SSIDS + 40 + 0, &ver, 4);
    uint32_t scan_type = DITING_WIFI_SCAN_TYPE_CACHED;
    memcpy(req + DITING_WIFI_SCAN_TYPE_MULTI, &scan_type, 4);

    struct diting_wifi_scan_multiple parsed;
    assert(diting_wifi_scan_multiple_parse(req, sizeof(req), &parsed) == 0);
    assert(parsed.named == 1);
    assert(parsed.wildcard == 1);
    assert(parsed.scan_type == DITING_WIFI_SCAN_TYPE_CACHED);
    const uint8_t *target = nullptr;
    uint32_t tlen = 99;
    diting_wifi_scan_multiple_target(&parsed, &target, &tlen);
    assert(target == nullptr && tlen == 0);

    // Single named SSID without wildcard
    count = 1;
    memcpy(req + DITING_WIFI_SCAN_SSID_COUNT, &count, 4);
    assert(diting_wifi_scan_multiple_parse(req, sizeof(req), &parsed) == 0);
    assert(parsed.named == 1 && parsed.wildcard == 0);
    diting_wifi_scan_multiple_target(&parsed, &target, &tlen);
    assert(target != nullptr && tlen == 6 && memcmp(target, "TestAP", 6) == 0);

    // Reject too many entries
    count = DITING_WIFI_SCAN_SSID_MAX + 1;
    memcpy(req + DITING_WIFI_SCAN_SSID_COUNT, &count, 4);
    assert(diting_wifi_scan_multiple_parse(req, sizeof(req), &parsed) == -1);
}

static void test_scan_result_timestamp(void) {
    struct diting_wifi_scan_result res;
    memset(&res, 0, sizeof(res));
    uint8_t ies[300];
    memset(ies, 0x5a, sizeof(ies));
    const uint64_t now_ns = 90000000000ULL;
    diting_wifi_scan_result_stamp(&res, ies, sizeof(ies), 2500u, now_ns, DITING_WIFI_SCAN_RESULT_BYTES);
    assert(res.age_ms == 2500u);
    assert(res.timestamp == now_ns - 2500000000ULL);
    assert(res.elements_length == 300u);
    assert(res.elements[299] == 0x5a);

    // Short buffer truncates IE room cleanly
    memset(&res, 0, sizeof(res));
    diting_wifi_scan_result_stamp(&res, ies, sizeof(ies), 100u, now_ns, DITING_WIFI_SCAN_ELEMENTS + 16u);
    assert(res.elements_length == 16u);
    assert(res.elements[15] == 0x5a && res.elements[16] == 0);
}

static void test_assoc_layouts(void) {
    struct diting_wifi_assoc_params p;
    uint32_t al = 0, au = 0;
    int modern = -1;

    // 1. iOS 27 656-byte layout (WPA2-Personal 0x10)
    struct diting_wifi_assoc_req27 r27;
    memset(&r27, 0, sizeof(r27));
    r27.version = 1; r27.auth_lower = 1; r27.auth_upper = 0x10;
    r27.network.ssid_length = 4; memcpy(r27.network.ssid, "Home", 4);
    r27.network.key_length = 8; r27.network.key_cipher = 10; memcpy(r27.network.key, "12345678", 8);
    assert(diting_wifi_decode_assoc(&r27, sizeof(r27), &p, &al, &au, &modern) == 0);
    assert(al == 1 && au == 0x10 && modern == 1 && p.ssid_length == 4 && p.key_length == 8 && p.key_cipher == 10);

    // 2. iPadOS 18 900-byte layout (WPA2-Personal 0x8)
    struct diting_wifi_assoc_req24 r24;
    memset(&r24, 0, sizeof(r24));
    r24.version = 1; r24.auth_lower = 1; r24.auth_upper = 0x8;
    r24.network.ssid_length = 5; memcpy(r24.network.ssid, "Lab5G", 5);
    assert(diting_wifi_decode_assoc(&r24, sizeof(r24), &p, &al, &au, &modern) == 0);
    assert(al == 1 && au == 0x8 && modern == 1 && p.ssid_length == 5 && p.key_length == 0);

    // 3. Legacy 592-byte layout
    struct diting_wifi_assoc_req_legacy r16;
    memset(&r16, 0, sizeof(r16));
    r16.version = 1; r16.auth_lower = 1; r16.auth_upper = 0x8;
    r16.network.ssid_length = 3; memcpy(r16.network.ssid, "Old", 3);
    assert(diting_wifi_decode_assoc(&r16, sizeof(r16), &p, &al, &au, &modern) == 0);
    assert(al == 1 && au == 0x8 && modern == 0 && p.ssid_length == 3);

    // An unknown auth type goes on only with a passphrase (WPA2/WPA3 mixed), not without (802.1X)
    assert(diting_wifi_auth_joinable(0, 0) && diting_wifi_auth_joinable(0x8, 0) && diting_wifi_auth_joinable(0x10, 8));
    assert(diting_wifi_auth_joinable(0x1000, 8) && !diting_wifi_auth_joinable(0x1000, 0));

    // 4. Reject unknown size or bad version
    assert(diting_wifi_decode_assoc(&r27, 400, &p, &al, &au, &modern) == -1);
    r27.version = 2;
    assert(diting_wifi_decode_assoc(&r27, sizeof(r27), &p, &al, &au, &modern) == -1);
}

static void test_channel_filter(void) {
    struct diting_wifi_channel c;
    // Standard 2.4 GHz (ch 1..14)
    assert(diting_wifi_fill_channel(&c, 2412) == 0 && c.channel == 1 && c.flags == (0x2u | 0x8u));
    assert(diting_wifi_fill_channel(&c, 2437) == 0 && c.channel == 6 && c.flags == (0x2u | 0x8u));
    assert(diting_wifi_fill_channel(&c, 2472) == 0 && c.channel == 13 && c.flags == (0x2u | 0x8u));
    assert(diting_wifi_fill_channel(&c, 2484) == 0 && c.channel == 14 && c.flags == (0x2u | 0x8u));
    // Standard 5 GHz (ch 36..177)
    assert(diting_wifi_fill_channel(&c, 5180) == 0 && c.channel == 36 && c.flags == (0x2u | 0x10u));
    assert(diting_wifi_fill_channel(&c, 5745) == 0 && c.channel == 149 && c.flags == (0x2u | 0x10u));
    assert(diting_wifi_fill_channel(&c, 5885) == 0 && c.channel == 177 && c.flags == (0x2u | 0x10u));
    // Reject 6 GHz and out-of-band / non-grid frequencies
    const uint32_t rejected[] = {0, 2407, 2413, 2477, 2490, 5175, 5182, 5890, 5955, 6115, 7115};
    for (uint32_t freq : rejected) {
        assert(!diting_wifi_is_2g_or_5g_freq(freq));
        assert(diting_wifi_fill_channel(&c, freq) == -1);
    }
}

static void test_scan_plan(void) {
    uint32_t delay_ms = 999u;
    // Cached scan (type 3) with held BSSes must still deliver an async kEvScanDone event.
    assert(diting_wifi_plan_scan(DITING_WIFI_SCAN_TYPE_CACHED, 0, 12, &delay_ms) ==
           DITING_WIFI_SCAN_ACTION_CACHED_EVENT);
    assert(delay_ms == DITING_WIFI_CACHED_SCAN_DELAY_MS);
    assert(diting_wifi_plan_scan(DITING_WIFI_SCAN_TYPE_CACHED, 1, 12, &delay_ms) ==
           DITING_WIFI_SCAN_ACTION_CACHED_EVENT);
    assert(delay_ms == DITING_WIFI_CACHED_SCAN_DELAY_MS);
    // Cached scan with empty cache while idle falls back to an on-air scan.
    assert(diting_wifi_plan_scan(DITING_WIFI_SCAN_TYPE_CACHED, 0, 0, &delay_ms) ==
           DITING_WIFI_SCAN_ACTION_AIR);
    assert(delay_ms == 0u);
    // Active scan while idle runs on-air.
    assert(diting_wifi_plan_scan(1u, 0, 12, &delay_ms) == DITING_WIFI_SCAN_ACTION_AIR);
    assert(delay_ms == 0u);
    // Active scan while joining/joined answers asynchronously from cache without disrupting link.
    assert(diting_wifi_plan_scan(1u, 1, 12, &delay_ms) == DITING_WIFI_SCAN_ACTION_CACHED_EVENT);
    assert(delay_ms == DITING_WIFI_JOINED_SCAN_DELAY_MS);
    assert(diting_wifi_plan_scan(1u, 1, 0, &delay_ms) == DITING_WIFI_SCAN_ACTION_CACHED_EVENT);
    assert(delay_ms == DITING_WIFI_AUTH_EMPTY_SCAN_DELAY_MS);
}

static void test_small_answers(void) {
    const int32_t bounds[4] = DITING_WIFI_RSSI_BOUNDS;
    assert(bounds[0] == 1 && bounds[1] <= bounds[3] && bounds[3] < bounds[2] && bounds[3] < -70);
    assert(diting_wifi_only_told(481) && diting_wifi_only_told(483) && !diting_wifi_only_told(20) && !diting_wifi_only_told(207));
}

static void test_scan_places(void) {
    struct diting_wifi_scan_reader r[2] = {};
    unsigned clock = 0;
    *diting_wifi_scan_place(r, 2, &clock, 0) = 4;     // the kernel is a reader like any other
    *diting_wifi_scan_place(r, 2, &clock, 50) = 7;
    assert(*diting_wifi_scan_place(r, 2, &clock, 0) == 4 && *diting_wifi_scan_place(r, 2, &clock, 50) == 7);
    assert(*diting_wifi_scan_place(r, 2, &clock, 60) == 0);   // takes the slot of 0, the longest idle
    assert(*diting_wifi_scan_place(r, 2, &clock, 50) == 7 && *diting_wifi_scan_place(r, 2, &clock, 0) == 0);
}

int main(void) {
    test_caps();
    test_small_answers();
    test_scan_places();
    test_scan_multiple();
    test_scan_plan();
    test_scan_result_timestamp();
    test_assoc_layouts();
    test_channel_filter();
    puts("WIFI_PROTOCOL27_HOST_TESTS_PASS");
    return 0;
}
"""


MAC = r"""
#include <assert.h>
#include <string.h>
#include "DitingWifiMac.h"
int main() {
    unsigned char m[6] = {9, 9, 9, 9, 9, 9};
    const unsigned char want[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    assert(!pong_wifi_mac_parse("02:11:22:33:44:55", m) && !memcmp(m, want, 6));
    assert(!pong_wifi_mac_parse("021122334455", m) && !memcmp(m, want, 6));
    const char *bad[] = {"", "0211223344", "02112233445566", "02:11:22:33:44:5g", "01:11:22:33:44:55",
                         "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff", "02-11-22-33-44-55"};
    for (const char *s : bad) assert(pong_wifi_mac_parse(s, m));
    assert(!memcmp(m, want, 6));  // a rejected address leaves the output alone

    const char xml[] = "<dict><key>UUID</key><string>00000000-0000-4000-8000-A0B1C2d3e4f5</string></dict>";
    const unsigned char uuid[6] = {0x02, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5};
    assert(!pong_wifi_mac_from_root_matching(xml, sizeof xml, m) && !memcmp(m, uuid, 6));
    assert(pong_wifi_mac_from_root_matching(xml, 50, m));  // cut inside the UUID
    assert(pong_wifi_mac_from_root_matching(nullptr, 0, m));
    const char broken[] = "<key>UUID</key><string>00000000-0000-4000-8000-A0B1C2d3e4_5</string>";
    assert(pong_wifi_mac_from_root_matching(broken, sizeof broken, m));

    const unsigned char zero[6] = {}, multicast[6] = {1, 2, 3, 4, 5, 6}, atheros[6] = {0, 3, 0x7f, 0x12, 1, 2};
    assert(!pong_wifi_mac_real(zero) && !pong_wifi_mac_real(multicast) && !pong_wifi_mac_real(atheros));
    assert(pong_wifi_mac_real(want));
}
"""

# The board data block that build-pong-ath11k.py puts into core.c, with ath11k reduced to what it uses.
BDF = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned u32;
#define ATH11K_DEFAULT_BOARD_FILE "board.bin"
struct ath11k_base { struct { struct { u32 chip_id, board_id; } target; } qmi; };
struct data { const char *fw; };
static const char *present;
#define IS_ERR(p) (!(p))
#define ath11k_info(ab, ...) ((void)(ab), fprintf(stderr, __VA_ARGS__))
#define ath11k_warn ath11k_info
static const char *ath11k_core_firmware_request(struct ath11k_base *, const char *name) {
    printf("%s ", name);
    return strcmp(present, "all") && strcmp(present, name) ? nullptr : present;
}
static void fetch(struct ath11k_base *ab, struct data *bd, const char *name) {
@BLOCK@
}
int main(int, char **v) {
    struct ath11k_base ab = {{{(u32)strtoul(v[1], 0, 0), (u32)strtoul(v[2], 0, 0)}}};
    struct data bd = {};
    present = v[3];
    fetch(&ab, &bd, v[4]);
    printf("%s", bd.fw ? "ok" : "missing");
}
"""


# The join record that build-pong-ath11k.py puts into nw_sta.c, with the station reduced to what it uses.
JOIN = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned char u8;
enum { NW_STA_AUTH = 3 };
static struct { int state, result, hs_stage; struct { u8 bssid[6]; } ap; } C;
@JOIN@
static void got(u8 type, u8 from, unsigned at, u8 low, u8 high) {
    u8 f[40] = {};
    f[0] = type; memset(f + 10, from, 6); f[at] = low; f[at + 1] = high;
    join_note_rx(f, sizeof f);
}
int main(void) {
    char s[230];
    memset(C.ap.bssid, 0xa5, 6);
    C.state = NW_STA_AUTH; C.result = 2; J.auth_tx = 8; J.freq = 5180;
    got(0xb0, 0x11, 28, 1, 0);                     /* another station's frame does not count */
    for (int i = 0; i < 8; i++) nw_sta_mgmt_done(3);
    nw_sta_mgmt_done(5); nw_sta_mgmt_done(77);
    join_note_step(); C.state = 1;
    nw_wifi_join_state(s, sizeof s); puts(s);
    assert(strstr(s, "step=auth result=2 freq=5180") && strstr(s, "auth=8/0") && strstr(s, "noack=8 discard=0 dropped=1 other=1"));
    got(0xb0, 0xa5, 28, 0, 0); got(0x10, 0xa5, 26, 41, 0); got(0xc0, 0xa5, 24, 15, 0);
    nw_wifi_join_state(s, sizeof s);
    assert(strstr(s, "auth=8/1 assoc=0/1 left=1 status=41 reason=15"));
    assert(!strstr(s, "a5"));
    memset(&J, 0xff, sizeof J); J.step = 4; g_probe_resp = ~0u; nw_wifi_join_state(s, 20); assert(strlen(s) == 19);
    return 0;
}
"""


# The command ring and the search of the firmware's dump.
CRASH = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "PongWifiCrash.h"
int main(void) {
    struct wifi_commands r = {}; char s[640]; unsigned w[3] = { 0, 0x1f, 0x64 };
    wifi_commands_text(&r, 0, s, sizeof s); assert(!s[0]);
    for (unsigned i = 0; i < 14; i++) wifi_command_add(&r, 'w', 0x5000 + i, 28, w, i % 4, 100 + i);
    wifi_command_add(&r, 'h', 0xb, 40, 0, 0, 115);
    wifi_commands_text(&r, 120, s, sizeof s); puts(s);
    assert(!strstr(s, "w5002/") && !strncmp(s, "w5003/28 v0 1f=64 -17;", 22) && strstr(s, "w5005/28 v0 -15;") && strstr(s, "hb/40 -5;"));
    char t[30]; memset(t, 'x', sizeof t); wifi_commands_text(&r, 120, t, 20); assert(strlen(t) == 19 && t[20] == 'x');
    static const char dump[] = "Asserted in:0x%x:0x%x, line#%d\0source/qdsp6/xdata.c:232 init\0\1\2ar_wal_vdev.c:77 x\0"
        "Asserted in:0x12:0x34, line#56\0\0a.c:1\0tail that is long enough to end";
    char text[200] = "";
    assert(wifi_crash_text(dump, sizeof dump, text, sizeof text, 0) == 3); puts(text);
    assert(!strcmp(text, "ar_wal_vdev.c:77 x | Asserted in:0x12:0x34, line#56 | a.c:1"));
    assert(wifi_crash_text("Asserted in", 11, text, sizeof text, 0) == 0);
    return 0;
}
"""


class PongWifi(unittest.TestCase):
    def test_join_record(self):
        build = load('build-pong-ath11k')
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / 'join.c', Path(tmp) / 'join'
            source.write_text(JOIN.replace('@JOIN@', build.STA_JOIN))
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', str(source), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, capture_output=True)

    def test_crash_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / 'crash.c', Path(tmp) / 'crash'
            source.write_text(CRASH)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-fsanitize=address,undefined', '-I', str(ROOT / 'drivers/DitingWifi/ath11k'),
                            str(source), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, capture_output=True)

    def test_console_and_log_name_no_network(self):
        net = (ROOT / 'drivers/DitingWifi/DitingWifiNet.cpp').read_text()
        for line in net.splitlines():
            if 'wifi_append(' in line or 'log(' in line:
                self.assertNotIn('ssid=%s', line)
                self.assertNotIn('%02x:%02x', line)
        self.assertIn('nw_wifi_join_state(join, sizeof join)', net)

    def test_protocol_layouts(self):
        run(PROTOCOL)

    def test_station_address(self):
        run(MAC)

    def test_board_data_choice(self):
        block = load('build-pong-ath11k').adapt_core_bdf(
            '\tbd->fw = ath11k_core_firmware_request(ab, name);')
        source = BDF.replace('@BLOCK@', block)
        for chip, board, present, name, want in (
                ('0', '0xff', 'all', 'board.bin', 'bdwlan.elf ok'),
                ('0x10', '0xff', 'all', 'board.bin', 'bdwlang.elf ok'),
                ('0', '0x0b', 'all', 'board.bin', 'bdwlan.e0b ok'),
                ('0x10', '0x8b', 'all', 'board.bin', 'bdwlang.e8b ok'),
                ('0', '0xf0', 'bdwlan.elf', 'board.bin', 'bdwlan.ef0 bdwlan.elf ok'),
                ('0', '0x102', 'bdwlan.elf', 'board.bin', 'bdwlan01.e02 bdwlan.elf ok'),
                ('0', '0xff', 'none', 'board.bin', 'bdwlan.elf missing'),
                ('0', '0x0b', 'all', 'regdb.bin', 'regdb.bin ok')):
            with self.subTest(chip=chip, board=board, present=present):
                self.assertEqual(run(source, args=(chip, board, present, name)), want)

    def test_generic_board_files_are_on_the_phone(self):
        listing = outside('work/phone-facts/firmware-listing.txt').read_text()
        for name in ('bdwlan.elf', 'bdwlang.elf'):
            self.assertIn('/vendor/firmware_mnt/image/qca6490/' + name, listing)
        self.assertNotIn('bd_l12', listing)

    def test_inputs_header_compiles(self):
        run(wifi_inputs_header() + 'int main(){return kDitingWifiRails[0].mv==1800&&kDitingWifiIpaRail.mv==2200&&kDitingWifiIpaRail.ppid==0x4a1&&kDitingWifiPhy[0].off==576&&'
            'kDitingPcieCollapseVote==0x62128&&kDitingWifiIpaMessage[0]&&kDitingWifiIpaWireBytes==64&&'
            'kDitingPciePhyStatus==0x214&&kDitingPciePhyStatusMask==64&&kDitingPciePhyPowerDown==0x240&&'
            'kDitingPcieAuxMhz==20&&kDitingPcieEpLatencyMs==10&&kDitingPcieTargetSpeed==2&&'
            'kDitingPciePerstDelayUs==1000&&kDitingPcieCollapseMask==1?0:1;}')

    def test_profile_matches_pong_fdt(self):
        dtb = outside('work/phone-facts/fdt.dtb').read_bytes()
        profile = json.loads((ROOT / 'configs/pong-wifi-sm8475.json').read_text())
        fdt = load('prepare-pong-wifi')
        live = fdt.describe(dtb, profile['pci'])
        for key, value in live['pcie'].items():
            self.assertEqual(profile['pcie'][key], value, key)
        for key in ('dma', 'msi'):
            self.assertEqual(profile[key], live[key], key)
        self.assertEqual(profile['source']['pcie'], live['source']['pcie'])
        self.assertEqual([{k: v for k, v in r.items() if k != 'physical'} for r in profile['rails']], live['rails'])
        self.assertEqual(profile['power_sequence'], select_power_inputs(profile, fdt.fdt_nodes(dtb)))

    def test_station_source_adaptation(self):
        build = load('build-pong-ath11k')
        shared = outside('build/wifi-src/sheng/drivers/Ath12kWifi/src')
        sta = build.adapt_nw_sta((shared / 'nw_sta.c').read_text())
        for text in ('else if (g_ops->bss_info_changed)', 'diting_conf_wmm(C.ap.ie, C.ap.ie_len);',
                     '0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00', 'BSS_CHANGED_PS',
                     'sta->max_rx_aggregation_subframes = 64;', 'diting_handle_action(skb); return;',
                     'memcmp(skb->data + 6, g_vif->addr, 6)', 'if (!memcmp(eth + 6, g_vif->addr, 6)) return;',
                     'BSS_CHANGED_ERP_CTS_PROT', 'g_hw->conf.listen_interval = 10;',
                     'b->freq >= 4900 && b->signal >= -75', 'cap.vht_cap_info = cpu_to_le32(vcap);',
                     'ctx->rx_chains_static = chains;',
                     'if (!rq) { if (g_ev.scan_done) g_ev.scan_done(); return; }', 'lx_now_ms() - g_connect_wait_at >= 2000',
                     'memcmp(g_bss[i].bssid, C.ap.bssid, 6))) {',
                     'if (kind == REQ_DISCONNECT) g_connect_waits = 0;\n    if (g_connect_waits && !g_scan_running)'):
            self.assertIn(text, sta)
        self.assertNotIn('%02x', sta)
        self.assertIn('w->rts_threshold = (u32)-1;',
                      build.adapt_nw_mac80211((shared / 'nw_mac80211.c').read_text()))
        ath = outside('build/wifi-src/linux/drivers/net/wireless/ath/ath11k')
        self.assertIn('HAL_HASH_ROUTING_RING_SW1 << 28;', build.adapt_hw_c((ath / 'hw.c').read_text()))
        self.assertIn('nw_sta_mgmt_done(tx_compl_param->status', build.adapt_wmi((ath / 'wmi.c').read_text()))
        self.assertIn('PONG WIFI BOARD ID', build.adapt_core_bdf((ath / 'core.c').read_text()))


if __name__ == '__main__':
    unittest.main()
