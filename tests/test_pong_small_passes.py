"""The rule of patches/mesa/pong/0002 (which passes leave GMEM), run against stub Turnip structs."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STUBS = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
struct size2 {unsigned width, height;};
struct tu_image {struct {size2 extent;} vk;};
struct tu_image_view {tu_image *image;};
struct pass_t {unsigned attachment_count;} pass{2};
struct cmd_t {struct {
    bool per_layer_render_area; struct {size2 extent;} render_areas[1]; const pass_t *pass; const tu_image_view *attachments[2];
    struct {bool sysmem_single_prim_mode; const char *gmem_disable_reason;} rp;
} state;};
static bool small_pass(cmd_t *cmd) {
'''
MAIN = r'''
   return false;
}
static bool run(unsigned w, unsigned h, size2 a, size2 b, bool reads = false, bool layers = false) {
    tu_image x{{a}}, y{{b}}; tu_image_view v{&x}, u{&y};
    cmd_t c{{layers, {{{w, h}}}, &pass, {&v, b.width ? &u : nullptr}, {reads, nullptr}}};
    return small_pass(&c);
}
int main(int argc, char **) {
    if (argc > 1) return run(12, 6, {640, 256}, {640, 256});            /* without the variable: as before */
    assert(run(12, 6, {640, 256}, {640, 256}) && run(640, 256, {640, 256}, {0, 0}));
    assert(!run(992, 320, {1216, 320}, {0, 0}));                        /* area too large */
    assert(!run(12, 6, {1080, 2412}, {0, 0}) && !run(12, 6, {640, 256}, {1080, 2412}));  /* an image that would get 20 MB for good */
    assert(!run(12, 6, {640, 256}, {640, 256}, true) && !run(12, 6, {640, 256}, {640, 256}, false, true));
    puts("PASS");
}
'''


class SmallPasses(unittest.TestCase):
    def test_rule(self):
        patch = (ROOT / 'patches/mesa/pong/0002-small-pass-sysmem.patch').read_text().splitlines()[2:]
        block = '\n'.join(line[1:] for line in patch if line.startswith('+'))
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.cpp'), Path(d, 't')
            src.write_text(STUBS + block + MAIN)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(src), '-o', str(exe)], check=True)
            env = {k: v for k, v in os.environ.items() if k != 'TU_SMALL_SYSMEM'}
            self.assertEqual(subprocess.run([str(exe), 'off'], env=env).returncode, 0)
            out = subprocess.run([str(exe)], env={**env, 'TU_SMALL_SYSMEM': '1'}, capture_output=True, text=True)
            self.assertEqual(out.stdout.strip(), 'PASS', out.stderr)


if __name__ == '__main__':
    unittest.main()
