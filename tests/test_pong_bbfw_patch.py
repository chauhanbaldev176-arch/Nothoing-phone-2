#!/usr/bin/env python3
"""Host test of pong-bbfw.patch: its unpacker against a small archive (and Apple's own, when it is at hand), and the fixed folder name."""
import hashlib, os, pathlib, re, subprocess, sys, tempfile, zipfile
ROOT = pathlib.Path(__file__).resolve().parent.parent
patch = (ROOT / 'patches/xnu-ios27/pong-bbfw.patch').read_text()
code = '\n'.join(l[1:] for l in patch.splitlines() if l.startswith('+') and not l.startswith('+++'))
code = code[code.index('static int\npong_bbfw_read'):].replace('\t\tpong_bbfw_stage_once(p, scratch, ctx);', '').replace('\t\tpong_bbfw_show(p, scratch);', '')
digest = hashlib.sha384(b'pong-ios27 local boot, not an Apple manifest').hexdigest().upper()
assert digest in code and b'not an Apple manifest'.decode() in (ROOT / 'scripts/build-pong-ios27-bootimg.py').read_text()
limit = re.search(r'^\+\tchar current\[(\d+)\];', patch, re.M).group(1)
shim = f'#define PATH_LIMIT {limit}\n' + r'''
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <zlib.h>
typedef FILE *vnode_t; typedef int vfs_context_t; typedef int proc_t; typedef long user_addr_t; typedef char *caddr_t;
#define NULLVP NULL
#define FREAD 1
#define FWRITE 2
#define O_CREAT 4
#define O_TRUNC 8
#define O_NOFOLLOW 16
#define UIO_READ 0
#define UIO_WRITE 1
#define UIO_SYSSPACE 0
#define IO_NOAUTH 0
#define VNODE_LOOKUP_NOFOLLOW 0
#define MNT_WAIT 0
#define Z_WAITOK 0
#define MAXPATHLEN 1024
#define vfs_context_ucred(c) 0
#define vfs_context_proc(c) 0
#define kalloc_data(n, f) malloc(n)
#define kfree_data(p, n) free(p)
#define VNOP_FSYNC(v, w, c) 0
#define native_gpu_addon_zalloc 0
#define native_gpu_addon_zfree 0
#define native_gpu_addon_mount(p, s, o, from, n, at, m, seen, own, stage, status) (*(stage) = 5, *(status) = 0)
static const char *root;
static char where[4096];
static const char *real(const char *p) { snprintf(where, sizeof where, "%s%s", root, p); return where; }
static int vn_rdwr(int rw, vnode_t v, caddr_t b, int n, off_t at, int s, int f, int c, int *resid, int p) {
    fseeko(v, at, SEEK_SET); *resid = n - (int)(rw ? fwrite(b, 1, n, v) : fread(b, 1, n, v)); return 0; }
static int vnode_open(const char *p, int f, int m, int l, vnode_t *v, int c) { *v = fopen(real(p), f & FWRITE ? "w+b" : "rb"); return *v ? 0 : ENOENT; }
static int vnode_close(vnode_t v, int f, int c) { return fclose(v); }
static int vnode_size(vnode_t v, off_t *n, int c) { fseeko(v, 0, SEEK_END); *n = ftello(v); return 0; }
static int vnode_lookup(const char *p, int f, vnode_t *v, int c) { *v = fopen(real(p), "rb"); return *v ? 0 : ENOENT; }
static void vnode_put(vnode_t v) { fclose(v); }
static int PE_parse_boot_argn(const char *n, void *v, int s) { *(int *)v = 1; return 1; }
static int diting_ios27_mkdir_parents(proc_t p, user_addr_t s, const char *path) {
    if (strlen(path) >= PATH_LIMIT) return ENAMETOOLONG;   /* the kernel helper's own limit */
    char q[4096]; snprintf(q, sizeof q, "%s", real(path));
    for (char *c = q + 1; *c; ++c) if (*c == '/') { *c = 0; mkdir(q, 0755); *c = '/'; } return 0; }
static int diting_ios27_write_file(proc_t p, user_addr_t s, const char *path, const char *t, int u, int g, int m) {
    FILE *f = fopen(real(path), "w"); fputs(t, f); fclose(f); return 0; }
'''
folder = f'private/var/ngpu/preboot/{digest}/usr/local/standalone/firmware/Baseband/Mav25'
def run(program, archive, tmp):
    base = pathlib.Path(tempfile.mkdtemp(dir=tmp))
    (base / 'usr/standalone/update').mkdir(parents=True)
    (base / 'private/var/ngpu').mkdir(parents=True)
    (base / 'usr/standalone/update/Mav25.Release.bbfw').symlink_to(archive)
    out = subprocess.run([program, str(base)], capture_output=True, text=True, timeout=60)
    assert out.returncode == 0, out.stderr
    return base, out.stdout
with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    (tmp / 't.c').write_text(shim + code + '\nint main(int c, char **v) { root = v[1]; pong_bbfw_stage_once(0, 0, 0); pong_bbfw_show(0, 0); return 0; }\n')
    subprocess.run(['cc', '-g', '-fsanitize=address,undefined', '-Wno-unused', '-o', tmp / 't', tmp / 't.c', '-lz'], check=True)
    small = tmp / 'small.zip'
    data = {'a.mbn': os.urandom(3 << 20), 'b.mbn': b'x' * (5 << 20), 'Options.plist': b'', 'one': b'1'}
    with zipfile.ZipFile(small, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, body in data.items(): z.writestr(name, body)
        z.writestr('stored', b's' * (2 << 20), zipfile.ZIP_STORED)
    base, said = run(tmp / 't', small, tmp)
    assert 'staged=5 of 5 err=0' in said, said
    assert all((base / folder / n).read_bytes() == b for n, b in data.items()) and (base / folder / 'stored').stat().st_size == 2 << 20
    assert (base / 'private/var/ngpu/bbfw-staged-1').exists()
    broken = bytearray(small.read_bytes()); broken[2000] ^= 0xff   # damaged data: no marker, so the next start tries again
    (tmp / 'broken.zip').write_bytes(broken[:len(broken) - 30])
    base, said = run(tmp / 't', tmp / 'broken.zip', tmp)
    assert not (base / 'private/var/ngpu/bbfw-staged-1').exists() and 'err=0' not in said.splitlines()[0], said
    apple = ROOT.parent / 'work/bbfw/Mav25.Release.bbfw'
    if apple.exists():
        base, said = run(tmp / 't', apple, tmp)
        with zipfile.ZipFile(apple) as z:
            assert all((base / folder / i.filename).read_bytes() == z.read(i) for i in z.infolist()), said
        print(said.strip())
print('OK')
