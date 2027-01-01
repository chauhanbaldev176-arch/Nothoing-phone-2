"""A new file gets the class of its folder, as on an iPhone; the patched functions run here against a small fake file system."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

PATCH = Path(__file__).resolve().parents[1] / 'patches/xnu-ios27/pong-dataprotect-inherit.patch'
STUB = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
typedef struct vn {int dir; uint32_t x;} *vnode_t; typedef struct {uint32_t *p;} *uio_t; typedef int vfs_context_t;
struct vnode_attr {uint32_t va_dataprotect_class; int active, supported;};
#define NULLVP ((vnode_t)0)
#define VATTR_IS_ACTIVE(v, f) ((v)->active)
#define VATTR_SET_ACTIVE(v, f) ((v)->active = 1)
#define VATTR_CLEAR_ACTIVE(v, f) ((v)->active = 0)
#define VATTR_SET_SUPPORTED(v, f) ((v)->supported = 1)
#define CAST_USER_ADDR_T(x) (x)
#define XATTR_NOSECURITY 0
#define UIO_SYSSPACE 0
#define UIO_READ 0
#define UIO_WRITE 1
#define NATIVE_DATAPROTECT_XATTR "x"
#define NATIVE_DATAPROTECT_CLASS_D 4
static uint32_t *slot;
static int uio_; static uio_t uio_create(int a, int b, int c, int d) {(void)a;(void)b;(void)c;(void)d; return (uio_t)&uio_;}
static void uio_addiov(uio_t u, uint32_t *p, size_t n) {(void)u;(void)n; slot = p;}
static void uio_free(uio_t u) {(void)u;}
static vfs_context_t vfs_context_kernel(void) {return 0;}
static int vnode_isreg(vnode_t v) {return !v->dir;}
static int vnode_isdir(vnode_t v) {return v->dir;}
static int native_dataprotect_emulated(vnode_t v) {(void)v; return 1;}
static int vn_getxattr(vnode_t v, const char *n, uio_t u, size_t *s, int o, int c) {(void)n;(void)u;(void)s;(void)o;(void)c; if (!v->x) return 93; *slot = v->x; return 0;}
static int vn_setxattr(vnode_t v, const char *n, uio_t u, int o, int c) {(void)n;(void)u;(void)o;(void)c; v->x = *slot; return 0;}
'''
MAIN = r'''
static uint32_t make(uint32_t folder, uint32_t asked, int *still) {
    struct vn d = {1, folder}, f = {0, 0}; struct vnode_attr a = {asked, asked != 0, 0}, g = {0, 1, 0};
    uint32_t c = native_dataprotect_create_begin(&d, &a);
    native_dataprotect_create_end(c, &f, &a, 0); *still = a.active;
    native_dataprotect_getattr(&f, &g, 0); return g.va_dataprotect_class;
}
int main(void) {
    int s;
    assert(make(0, 0, &s) == 4 && !s);              /* nothing known: class D, as before */
    for (uint32_t c = 1; c <= 7; ++c) {
        assert(make(c, 0, &s) == c && !s);          /* inherited; the caller's request stays empty */
        if (c != 4) assert(make(0, c, &s) == c && !s);   /* asked for: kept, not passed on */
        if (c != 4) assert(make(1, c, &s) == c);    /* asked for wins over the folder's */
    }
    assert(make(1, 4, &s) == 4);                    /* class D asked for inside a class A folder */
    struct vn d = {1, 3}; struct vnode_attr a = {0, 0, 0};
    native_dataprotect_create_end(native_dataprotect_create_begin(&d, &a), NULLVP, &a, 0);   /* creation failed */
    return 0;
}
'''


class DataProtectInherit(unittest.TestCase):
    def test_new_files(self):
        text = '\n'.join(line[1:] for line in PATCH.read_text().split('\n')[3:] if line[:1] in ('+', ' '))
        last = 'native_dataprotect_setattr(vp, vap, ctx);\n\t}\n}\n'
        body = text[text.index('#define NATIVE_DATAPROTECT_INHERITED'):text.index(last) + len(last)]
        self.assertIn('native_dataprotect_create_begin', body)
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.c'), Path(d, 't')
            src.write_text(STUB + body + MAIN)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
