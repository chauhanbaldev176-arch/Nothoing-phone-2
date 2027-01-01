#!/usr/bin/env python3
"""Host test of native_storage_fsctl in pong-space-attribution.patch: what spaceattributiond is told about Data."""
import re, subprocess, tempfile
from pathlib import Path
PATCH = Path(__file__).resolve().parent.parent / 'patches/xnu-ios27/pong-space-attribution.patch'
added = '\n'.join(l[1:] for l in PATCH.read_text().splitlines() if l.startswith('+') and not l.startswith('+++'))
code = added[added.index('bool\nnative_storage_measurable('):]
code = code[:re.search(r'^native_storage_fsctl\(.*?^}$', code, re.S | re.M).end()]
SOURCE = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
typedef const char *mount_t; typedef struct {mount_t mp; int dir;} *vnode_t; typedef int vfs_context_t; typedef char *caddr_t;
static int native_storage_saf = 1, entitled = 1, calls, kept;
static mount_t native_storage_data;
static mount_t vnode_mount(vnode_t vp) {return vp->mp;}
static int vnode_isdir(vnode_t vp) {return vp->dir;}
static bool IOCurrentTaskHasEntitlement(const char *e) {return entitled && !strcmp(e, "com.apple.private.apfs.space-attribution");}
static int VNOP_IOCTL(vnode_t vp, u_long cmd, caddr_t data, int options, vfs_context_t ctx);
''' + code + r'''
/* what APFS does on a volume without space attribution */
static int VNOP_IOCTL(vnode_t vp, u_long cmd, caddr_t data, int options, vfs_context_t ctx) {
	(void)options; (void)ctx; ++calls;
	if (cmd == NATIVE_APFS_VOLUME_ROLE) {*(uint16_t *)data = 0; return 0;}
	if (cmd != NATIVE_APFS_DIR_STATS) {return ENOTSUP;}
	struct native_dir_stats *s = (void *)data; uint64_t flags = s->flags, inode = s->inode;
	if (s->op == 1) {return flags & 0x98 ? ENOTSUP : 0;}
	memset(&s->flags, 0, sizeof(*s) - 8);
	if (!vp->dir) {return EINVAL;}
	if (!kept && (flags & 1)) {return ENOTSUP;}
	s->count = 7; s->size = flags & 2 ? inode : 5000; s->clone_size = 1;
	return 0;
}
#define ASK(v, c, p) native_storage_fsctl(v, c, (caddr_t)&p, 1, 0)
int main(void) {
	__typeof__(*(vnode_t)0) data_v = {"data", 1}, os_v = {"os", 1}, file_v = {"data", 0};
	vnode_t data = &data_v, os = &os_v, file = &file_v;
	struct native_dir_stats s = {3, 0, 1}; uint16_t role = 9; _Alignas(8) char telem[248] = {2};
	assert(!native_storage_measurable() && ASK(data, NATIVE_APFS_DIR_STATS, s) == ENOTSUP);     /* not mounted yet */
	native_storage_data = data->mp; assert(native_storage_measurable());
	for (int i = 0; i < 3; ++i) {                                   /* other volumes, other tasks, turned off: as before */
		vnode_t v = i ? data : os; entitled = i != 1; native_storage_saf = i != 2;
		s = (struct native_dir_stats){3, 0, 1};
		assert(ASK(v, NATIVE_APFS_DIR_STATS, s) == ENOTSUP);
		assert(ASK(v, NATIVE_APFS_VOLUME_ROLE, role) == 0 && role == 0);
		assert(ASK(v, NATIVE_APFS_SPEC_TELEM, telem) == ENOTSUP && !telem[7]);
	}
	entitled = native_storage_saf = 1;
	assert(ASK(data, NATIVE_APFS_VOLUME_ROLE, role) == 0 && role == 0x40);
	assert(ASK(data, NATIVE_APFS_SPEC_TELEM, telem) == 0 && telem[7] == 1);
	telem[0] = 1; telem[7] = 0; assert(ASK(data, NATIVE_APFS_SPEC_TELEM, telem) == ENOTSUP && !telem[7]);
	for (kept = 0; kept < 2; ++kept) {
		s = (struct native_dir_stats){3, 0, 1}; calls = 0;
		assert(ASK(data, NATIVE_APFS_DIR_STATS, s) == 0 && calls == 2 - kept);
		assert(s.flags == 4 && (s.valid & 0xb) == 0xb && s.count == 7 && s.size == 5000 && !s.clone_size && !s.purgeable_size);
		s = (struct native_dir_stats){3, 0, 3, 0, 42};          /* by inode: the second try still knows which */
		assert(ASK(data, NATIVE_APFS_DIR_STATS, s) == 0 && s.size == 42);
	}
	kept = 0;
	s = (struct native_dir_stats){3, 0, 1}; assert(ASK(file, NATIVE_APFS_DIR_STATS, s) == EINVAL);
	s = (struct native_dir_stats){3, 0, 0x20}; assert(ASK(data, NATIVE_APFS_DIR_STATS, s) == 0 && !(s.flags & 4));
	s = (struct native_dir_stats){3, 1, 0x11c}; assert(ASK(data, NATIVE_APFS_DIR_STATS, s) == 0 && s.flags == 0x11c);
	assert(ASK(file, NATIVE_APFS_DIR_STATS, s) == ENOTSUP);
	assert(ASK(data, 0xc0384a74u, telem) == ENOTSUP);               /* the clone map stays refused */
	return 0;
}
'''
with tempfile.TemporaryDirectory() as work:
    c, exe = Path(work) / 't.c', Path(work) / 't'
    c.write_text(SOURCE)
    subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Werror', '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('OK')
