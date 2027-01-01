#!/usr/bin/env python3
"""Host test of the functions pong-storage.patch adds to bsd/vfs/kpi_vfs.c: iPhone Storage's sums and protected files."""
import re, subprocess, tempfile
from pathlib import Path
PATCH = Path(__file__).resolve().parent.parent / 'patches/xnu-ios27/pong-storage.patch'
added = '\n'.join(l[1:] for l in PATCH.read_text().splitlines() if l.startswith('+') and not l.startswith('+++'))
def function(name):
    return re.search(r'^static [\w ]+\n%s\(.*?^}$' % name, added, re.S | re.M)[0]
SOURCE = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
typedef struct {struct {uint32_t f_bsize;} mnt_vfsstat;} *mount_t;
struct vfs_attr {uint64_t active, supported, f_blocks, f_bused; uint32_t f_bsize;};
enum {VFSATTR_f_blocks = 1, VFSATTR_f_bused = 2, VFSATTR_f_bsize = 4};
#define VFSATTR_IS_ACTIVE(s, a) ((s)->active & VFSATTR_ ## a)
#define VFSATTR_IS_SUPPORTED(s, a) ((s)->supported & VFSATTR_ ## a)
#define VFSATTR_RETURN(s, a, x) do {(s)->a = (x); (s)->supported |= VFSATTR_ ## a;} while (0)
typedef int vnode_t, vfs_context_t;
#define NULLVP 0
struct vnode_attr {uint32_t active, supported, va_dataprotect_class;};
#define VATTR_IS_ACTIVE(v, a) ((v)->active & 1)
#define VATTR_SET_ACTIVE(v, a) ((v)->active |= 1)
#define VATTR_CLEAR_ACTIVE(v, a) ((v)->active &= ~1u)
static mount_t native_storage_data, native_storage_preboot;
static uint64_t native_storage_os_bytes, native_storage_systemos_bytes;
static int plain = 1; static uint32_t kept;
static int native_dataprotect_emulated(vnode_t vp) {(void)vp; return plain;}
static void native_dataprotect_setattr(vnode_t vp, struct vnode_attr *vap, vfs_context_t ctx) {(void)ctx; assert(vp); kept = vap->va_dataprotect_class; vap->supported |= 1; vap->active &= ~1u;}
''' + '\n'.join(map(function, ('native_storage_one_container', 'native_dataprotect_create_begin', 'native_dataprotect_create_end'))) + r'''
/* what APFS does on a volume without content protection */
static int make(struct vnode_attr *vap, uint32_t class, int fails) {
	*vap = (struct vnode_attr){.active = 3, .va_dataprotect_class = class}; kept = 0;
	uint32_t held = native_dataprotect_create_begin(1, vap);
	int err = fails ? EEXIST : (vap->active & 1) && (class == 1 || class == 2 || class == 6) ? ENOTSUP : 0;
	native_dataprotect_create_end(held, err ? NULLVP : 2, vap, 0);
	return err;
}
int main(void) {
	const uint64_t os = 10580131840, sys = 6322913280, data = 17179869184, free_ = 14000000000 / 4096;
	__typeof__(*(mount_t)0) d = {{4096}}, p = {{4096}}, other = {{4096}};
	struct vfs_attr v = {7, 7, data / 4096, 700000, 4096};
	native_storage_one_container(&d, &v); assert(v.f_blocks == data / 4096);           /* nothing set yet */
	native_storage_data = &d; native_storage_preboot = &p; native_storage_os_bytes = os; native_storage_systemos_bytes = sys;
	native_storage_one_container(&other, &v); assert(v.f_blocks == data / 4096 && v.f_bused == 700000);
	native_storage_one_container(&d, &v); assert(v.f_blocks * 4096 == os + sys + data && v.f_bused == 700000);
	struct vfs_attr b = {2, 0, 0, 0, 0};
	native_storage_one_container(&p, &b); assert(b.f_bused * 4096 == sys && b.supported == 2);
	assert((v.f_blocks - free_) * 4096 > os + b.f_bused * 4096);                        /* used is more than System */
	d.mnt_vfsstat.f_bsize = 0; v.supported = 1; native_storage_one_container(&d, &v);   /* no block size: no change, no crash */
	struct vnode_attr a;
	for (uint32_t class = 1; class <= 7; ++class) {
		int shim = class == 1 || class == 2 || class == 6;
		assert(make(&a, class, 0) == 0 && kept == (shim ? class : 0));
		assert(make(&a, class, 1) == EEXIST && !kept && a.active == 3 && a.va_dataprotect_class == class);   /* the caller tries again */
	}
	plain = 0; assert(make(&a, 1, 0) == ENOTSUP);                                       /* other volumes: as before */
	return 0;
}
'''
with tempfile.TemporaryDirectory() as work:
    c, exe = Path(work) / 't.c', Path(work) / 't'
    c.write_text(SOURCE)
    subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', c, '-o', exe], check=True)
    subprocess.run([exe], check=True)
print('ok')
