#!/usr/bin/env python3
"""Host test of pong-appsync.patch: which paths count as an app the user installed, and that appsync=0 or no argument turns it off."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parent.parent
patch = (ROOT / 'patches/xnu-ios27/pong-appsync.patch').read_text()
code = '\n'.join(l[1:] for l in patch.splitlines() if l.startswith('+') and not l.startswith('+++'))
rule = re.search(r'^bool\npong_user_app_path\(const char \*path\)\n\{.*?^\}\n', code, re.M | re.S)[0]
A = '/private/var/containers/Bundle/Application/1234/Feather.app/'
YES = [A + 'Feather', A + 'Frameworks/a.framework/a', '/private/var/installd/Library/Caches/x/Payload/T.app/T']
NO = ['/usr/libexec/installd', '/Applications/Maps.app/Maps', '/System/Library/CoreServices/SpringBoard.app/SpringBoard', A[:-1],
      '/private/var/tmp/tool', '/private/var/.app/x', '/private/var/a.application/x', '/private/var/x.app/../../../usr/bin/login',
      '/private/var/x.app/./y', '/private/variant/x.app/x', '']
source = '''#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#define MAXPATHLEN 1024
static int arg, have;
static char *strnstr(const char *s, const char *f, size_t n) { (void)n; return (char *)strstr(s, f); }
static bool PE_parse_boot_argn(const char *n, void *v, int s) { (void)s; if (strcmp(n, "appsync") || !have) return false; *(int *)v = arg; return true; }
''' + rule + '''
int main(int c, char **v) { have = v[1][0] != '-'; arg = v[1][0] == '1'; if (pong_user_app_path(NULL)) return 1;
 for (int i = 2; i < c; i++) { putchar(pong_user_app_path(v[i]) ? 'Y' : 'n'); }
 return 0; }
'''
with tempfile.TemporaryDirectory() as t:
    c = pathlib.Path(t, 't.c'); c.write_text(source)
    subprocess.run(['cc', '-Wall', '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined', '-o', t + '/t', c], check=True)
    run = lambda on: subprocess.run([t + '/t', on, *YES, *NO], check=True, capture_output=True, text=True).stdout
    assert run('1') == 'Y' * len(YES) + 'n' * len(NO), run('1')
    assert set(run('0')) == set(run('-')) == {'n'}
assert 'load_result.platform_binary = 0;' in code and 'pong_user_app_trust(path, tmp_blob.csb_cdhash' in code
# calls-108: the first outside app panicked the kernel, as the list was sealed after start; and Apple's own apps lost their rights.
assert '-SECURITY_READ_ONLY_LATE(TrustCacheRuntime_t) trust_cache_rt_storage;' in patch and '+TrustCacheRuntime_t trust_cache_rt_storage;' in patch
assert 'token.trustCache->type == kTCTypeEngineering' in code and 'pong_user_app_added(path, csblob_get_cdhash(blob))' in code
print('app path rule OK:', len(YES), 'yes,', len(NO), 'no')
