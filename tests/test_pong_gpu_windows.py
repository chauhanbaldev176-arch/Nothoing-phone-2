"""Every program that drew in run calls-9 still gets graphics address space, and Safari's drawing process gets 512 MiB, as do Maps and Photos."""
import pathlib, re, subprocess, tempfile, unittest

SOURCE = pathlib.Path(__file__).parents[1] / 'drivers/DitingAdreno/submit/NativeAdrenoPublish.cpp'
MAIN = r'''
int main() {
    const char *names[] = {"backboardd", "SpringBoard", "iconservicesagent", "MercuryPosterExtens", "WidgetRenderer_Defa",
                           "com.apple.WebKit.GP", "WidgetRenderer_Defa", "MobileSafari", "avconferenced", "InputUI", "Maps", "Photos",
                           "MobilePhone", "Preferences", "MobileSMS", "Health"};
    for (unsigned i = 0; i < 16; ++i) {
        const auto w = clientWindow(i, names[i]);
        if (!i) assert(w.bytes == 2ull << 30);
        assert(w.bytes >= (i == 5 || i == 10 || i == 11 ? 512u : 128u) << 20 && w.start + w.bytes <= 0x200000000ull);
        for (unsigned j = 0; j < i; ++j) assert(w.start >= g.windows[j].start + g.windows[j].bytes || g.windows[j].start >= w.start + w.bytes);
        g.windows[i] = w; g.slots[i] = true;
    }
}
'''

class Windows(unittest.TestCase):
    def test_all_fit(self):
        body = re.search(r'static NativeAdrenoClientWindow clientWindow\(.*?\n}\n', SOURCE.read_text(), re.S)[0]
        head = '#include <cassert>\n#include <cstdint>\n#include <cstring>\nstruct NativeAdrenoClientWindow {uint64_t start=0,bytes=0;};\n' \
               'constexpr unsigned NativeAdrenoMaxClients=16;\nstruct {bool slots[16]{};NativeAdrenoClientWindow windows[16]{};} g;\n'
        with tempfile.TemporaryDirectory() as d:
            (pathlib.Path(d) / 't.cpp').write_text(head + body + MAIN)
            subprocess.run(['c++', '-std=c++17', '-o', f'{d}/t', f'{d}/t.cpp'], check=True)
            subprocess.run([f'{d}/t'], check=True)

    def test_smmu_takes_both_widths(self):
        kit = SOURCE.parents[1] / 'ArmSmmu4K'
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['cc', '-std=gnu11', '-w', '-I', kit, '-o', f'{d}/t', pathlib.Path(__file__).with_name('adreno_smmu_width.c'),
                            *(p for p in kit.glob('*.c') if 'Mmio' not in p.name)], check=True)
            subprocess.run([f'{d}/t'], check=True)

if __name__ == '__main__':
    unittest.main()
