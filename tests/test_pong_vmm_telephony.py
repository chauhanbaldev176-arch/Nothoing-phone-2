#!/usr/bin/env python3
"""Host test of pong-vmm-telephony.patch: only the telephony programs, and only with pong_cell_ui=1, hear that this is no virtual machine."""
import pathlib, re, subprocess, tempfile
patch = (pathlib.Path(__file__).resolve().parent.parent / 'patches/xnu-ios27/pong-vmm-telephony.patch').read_text()
sysctl, vfs = patch.split('--- a/security/mac_vfs.c')
assert vfs.index('pong_hide_from_telephony(vp)') < vfs.index('return ENOENT;') < vfs.index('SECURITY_MAC_CHECK_ENFORCE')
hide = re.search(r'static bool\npong_hide_from_telephony.*?\n}\n', '\n'.join(l[1:] for l in vfs.splitlines()), re.S)[0]
code = '\n'.join(l[1:] for l in sysctl.splitlines() if l.startswith('+') and not l.startswith(('+++', '+#include', '+\tvmm_present')))
assert '+\tvmm_present = vmm_present && !pong_telephony_caller();' in patch
main = r'''
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <string.h>
static int ui, uid; static const char *name_now;
static int PE_parse_boot_argn(const char *n, void *v, int s) { *(int *)v = ui; return ui >= 0; }
static const char *more = "";
static int PE_parse_boot_arg_str(const char *n, char *v, int s) { assert(!strcmp(n, "pong_real")); strncpy(v, more, s - 1); return *more != 0; }
static void proc_selfname(char *b, int n) { strncpy(b, name_now, n - 1); }
static int kauth_getuid(void) { return uid; }
struct vnode { const char *v_name; };
''' + code + '\n' + hide + r'''
static bool ask(int u, int id, const char *n) { ui = u; uid = id; name_now = n; return pong_telephony_caller(); }
int main(void) {
    assert(ask(1, 25, "CommCenter") && ask(1, 25, "abm-helper") && ask(1, 205, "locationd") && ask(1, 263, "gpsd") && ask(1, 0, "corebrightnessd") && !ask(1, 501, "backboardd") && ask(1, 0, "CommCenterRootHelper") && ask(1, 501, "CommCenterMobileHelper"));
    assert(!ask(1, 0, "launchd") && !ask(1, 501, "SpringBoard") && !ask(1, 501, "backboardd"));
    assert(ask(1, 501, "Preferences") && ask(1, 501, "sharingd")); more = "Weather,,hapticd"; assert(ask(1, 501, "Weather") && ask(1, 501, "hapticd") && !ask(1, 501, "Weath") && !ask(1, 501, "") && !ask(1, 501, "SpringBoard") && !ask(0, 501, "hapticd")); more = "";
    struct vnode cache = {"com.apple.MobileGestalt.plist"}, other = {"Info.plist"}, none = {0};
    ask(1, 25, "CommCenter"); assert(pong_hide_from_telephony(&cache) && !pong_hide_from_telephony(&other) && !pong_hide_from_telephony(&none));
    ask(1, 501, "MobileGestaltHelper"); assert(!pong_hide_from_telephony(&cache));
    ask(0, 25, "CommCenter"); assert(!pong_hide_from_telephony(&cache));
    assert(!ask(0, 25, "CommCenter") && !ask(-1, 25, "CommCenter")); }
'''
with tempfile.TemporaryDirectory() as t:
    c = pathlib.Path(t) / 't.c'; c.write_text(main)
    subprocess.run(['cc', '-o', t + '/t', c], check=True); subprocess.run([t + '/t'], check=True)
print('OK')
