"""The modem driver's logic against a fake modem and a fake IPA, its addresses against pong's FDT, and that it is off by default and has no
way to write storage. Parts that need the phone's files (work/phone-facts) skip without them."""
import json
import re
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/PongModem'
SOURCE = (DRIVER / 'PongModem27.cpp').read_text()
FACTS = Path.home() / 'hakios/work/phone-facts'
IMAGE = FACTS / 'firmware/vendor/firmware_mnt/image'
CHECKED = ['-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
sys.path.insert(0, str(ROOT / 'tools/fwpack'))
import fwpack  # noqa: E402


def code(text):
    return re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S)


class Modem(unittest.TestCase):
    def run_test(self, source, *flags, args=()):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['clang++' if source.endswith('.cpp') else 'clang', *flags, *CHECKED, str(ROOT / 'tests' / source), '-o', t + '/t'], check=True)
            subprocess.run([t + '/t', *args], check=True)

    def test_kernel_patches_are_listed(self):
        """A patch missing from `series` is left out of the kernel without a word (all48: GPS)."""
        folder = Path(__file__).resolve().parents[1] / 'patches/xnu-ios27'
        listed = (folder / 'series').read_text().split()
        self.assertEqual([p.name for p in sorted(folder.glob('pong-*.patch')) if p.name not in listed], [])

    def test_services(self):
        self.run_test('test_pong_modem.c', '-std=gnu11')

    def test_gnss(self):
        self.run_test('test_pong_gnss.c', '-std=gnu11')
        # Where the phone is never reaches a log or the console: none of the fix's fields is named near a print.
        text = code(SOURCE)
        for line in text.split(';'):
            if re.search(r'\b(IOLog|snprintf|add|say)\s*\(', line):
                self.assertNotRegex(line, r'gnssFix|gnssHints|gnss\.fix\b|\.(lat|lon|alt|hacc)\b')
        self.assertIn('const bool isGpsd = !strcmp(name, "gpsd");', text)
        self.assertIn('const bool isLocsim = !strcmp(name, "locsim");', text)
        self.assertIn('if ((!isGpsd && !isLocsim) || !csproc_get_platform_binary(current_proc())) return EPERM;', text)
        self.assertIn('if (isLocsim && request->newptr) return EPERM;', text)

    def test_ipa(self):
        self.run_test('test_pong_ipa.cpp', '-std=gnu++17', '-Wno-unused-parameter', '-Wno-missing-field-initializers')

    def test_data(self):
        with tempfile.TemporaryDirectory() as t:
            args = []
            if (IMAGE / 'modem_pr').is_dir():
                (Path(t) / 'tar').write_bytes(fwpack.modem_tar(FACTS / 'firmware', fwpack.read_listing(FACTS / 'firmware-listing.txt')))
                args = [t + '/tar']
            self.run_test('test_pong_modem_data.c', '-std=gnu11', args=args)

    @unittest.skipUnless(IMAGE.is_dir(), 'no firmware pull')
    def test_locator_table(self):
        """Every domain and service of the phone's own .jsn files, and no other."""
        phone = set()
        for f in IMAGE.glob('*.jsn'):
            d = json.loads(f.read_text())
            where = d['sr_domain']
            services = {'%s/%s' % (s['provider'], s['service']) for s in d['sr_service']}
            self.assertIn('tms/servreg', services)
            phone.add(('/'.join((where['soc'], where['domain'], where['subdomain'])), where['qmi_instance_id'], *sorted(services - {'tms/servreg'})))
        table = re.search(r'pong_domains\[\] = \{(.*?)\};', (DRIVER / 'PongModemFiles.h').read_text(), re.S).group(1)
        ours = {(d, int(i)) + ((s,) if s else ()) for d, i, s in re.findall(r'\{"([^"]+)", (\d+), (?:0|"([^"]+)")\}', table)}
        self.assertEqual(ours, phone)

    @unittest.skipUnless((FACTS / 'fdt.dts').is_file(), 'no FDT')
    def test_addresses(self):
        fdt = (FACTS / 'fdt.dts').read_text()

        def cells(node, name):
            body = fdt[fdt.index('\t' + node + ' {'):]
            text = re.search(r'\t%s = <([^>]*)>' % re.escape(name), body[:body.index('\n' + re.match(r'\t*', fdt[fdt.rindex('\n', 0, fdt.index('\t' + node + ' {')) + 1:]).group() + '};')])
            return [int(x, 16) for x in text.group(1).split()]
        header = (DRIVER / 'PongIpa.h').read_text()
        ours = {k: int(v, 0) for k, v in re.findall(r'#define PONG_IPA_(\w+) (\w+?)u', header)}
        base, base_bytes, gsi, gsi_bytes = cells('qcom,ipa@3e00000', 'reg')
        self.assertEqual(ours['CONFIG'], base + cells('qcom,ipa@3e00000', 'qcom,ipa-cfg-offset')[0])
        self.assertLess(ours['CONFIG'] + ours['CONFIG_BYTES'], base + cells('qcom,ipa@3e00000', 'qcom,entire-ipa-block-size')[0])
        self.assertEqual((ours['GSI'], ours['PAS']), (gsi, cells('qcom,ipa@3e00000', 'pas-ids')[0]))
        self.assertLess(ours['GSI_BYTES'], gsi_bytes)
        self.assertEqual(cells('qcom,ipa@3e00000', 'qcom,ipa-hw-ver'), [22])
        self.assertEqual([0, ours['METADATA'], 0, ours['METADATA_BYTES']], cells('ipa_fw_region@8b900000', 'reg'))
        self.assertEqual([0, ours['FIRMWARE'], 0, ours['FIRMWARE_BYTES']], cells('ipa_gsi_region@8b910000', 'reg'))
        self.assertEqual(cells('ipa_smmu_ap', 'iommus')[1:], [ours['STREAM'], 0])
        self.assertEqual(cells('ipa_smmu_ap', 'qcom,additional-mapping'), [ours['IMEM'], ours['IMEM'], ours['IMEM_BYTES']])
        self.assertEqual(cells('ipa_smmu_ap', 'qcom,ipa-q6-smem-size'), [ours['SMEM_BYTES']])
        self.assertEqual(cells('ipa_smmu_ap', 'qcom,ipa-dma-addr-pool')[0], ours['IOVA'])
        shared = int(re.search(r'PongRmtfsShared = (\w+)', (DRIVER / 'PongRmtfs.h').read_text()).group(1), 0)
        self.assertEqual(cells('qcom,rmtfs_sharedmem@0', 'reg'), [0, shared])
        meta, bytes_ = (int(x, 0) for x in re.search(r'kMeta = (\w+), kMetaSize = (\w+);', SOURCE).groups())
        self.assertEqual([0, meta, 0], cells('cvp_region@9ee00000', 'reg')[:3])
        self.assertLessEqual(bytes_ + shared + 4096, cells('cvp_region@9ee00000', 'reg')[3])
        adsp = (ROOT / 'drivers/DitingPower/DitingAdsp.cpp').read_text()
        self.assertIn('kAdspBase = 0x%x, kAdspSize = 0x%x' % tuple(cells('mpss_region@8bc00000', 'reg')[1::2]), adsp)
        self.assertIn('kItemIn = %d, kItemOut = %d, kItemCrash = 421' % tuple(cells('qcom,smp2p-modem', 'qcom,smem')), adsp)

    @unittest.skipUnless(IMAGE.is_dir(), 'no firmware pull')
    def test_ipa_firmware_fits(self):
        image = fwpack.dsp_image(FACTS / 'firmware', 'ipa_fws', fwpack.read_listing(FACTS / 'firmware-listing.txt'))
        self.assertEqual(image[:4], b'\x7fELF')
        self.assertLess(len(image), 0xa000)

    def test_off_by_default(self):
        self.assertIn('!PE_parse_boot_argn("pong_modem", &modemMode, sizeof modemMode) || !modemMode) return;', SOURCE)
        self.assertIn('if (modemMode > StageData) {say(', SOURCE)
        for f in [ROOT / 'board.toml', *(ROOT / 'scripts').glob('*.py'), *(ROOT / 'configs').rglob('*')]:
            if f.is_file():
                self.assertNotIn(b'pong_modem=', f.read_bytes(), f)

    def test_bridge_is_optional(self):
        """The CommCenter bridge and its device tree node come with pong_cell_ui=1 alone, and no IMEI is in the tree."""
        bridge, build = (DRIVER / 'PongCommCenter27.h').read_text(), (ROOT / 'scripts/build-pong-ios27-bootimg.py').read_text()
        self.assertIn('if (!cellUi || !coachz_baseband_enabled()) return;', bridge)
        self.assertIn("if a.startswith('pong_cell_ui=')][-1:] == ['pong_cell_ui=1']", build)
        self.assertIn('bool imsWanted() {return cellUi && (cellVoice || cellSms);}', bridge)
        self.assertIn('if (ipa.up && commcenter::imsWanted()) offers[', SOURCE)
        self.assertNotIn('PongHostVoice', code(bridge + SOURCE))  # calls start in iOS alone: this driver only lets them pass
        self.assertNotRegex(build, r"\('(?:device-imei|imeisv)")
        for f in ('board.toml', 'os-profiles/ios-27.2.1-24B156/profile.toml'):
            self.assertNotRegex((ROOT / f).read_text(), 'pong_cell_(ui|voice|sms)=')

    def test_device_id_needs_no_imei(self):
        profile = tomllib.loads((ROOT / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())
        self.assertEqual(profile['adt']['product']['u32']['udid-version'], 2)

    def test_modem_reset_is_announced(self):
        """Off, iOS never hears that its reset took the modem down and restarts it every 20 s (calls-9)."""
        self.assertRegex(code((DRIVER / 'PongCommCenter27.h').read_text()), r'native_xigua_abp\[24\] = \{1\}')
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['c++', '-std=c++17', '-fpermissive', '-w', f'-I{DRIVER}/sdx70/commcenter', f'-I{DRIVER}/sdx70/include',
                            '-o', f'{d}/t', str(ROOT / 'tests/test_pong_modem_reset.cpp')], check=True)
            subprocess.run([f'{d}/t'], check=True, stdout=subprocess.DEVNULL)

    def test_no_storage(self):
        """The one door to storage is pong_efs_read, which only reads (tests/test_pong_efs_read.py), and only from the EFS stage on."""
        text = ''.join(code(f.read_text()) for f in sorted(DRIVER.glob('*')) if f.suffix in ('.h', '.cpp'))
        for word in ('modemst', 'persist', '"fsc', '"fsg', 'NativeUfs', 'vnode_', 'IOBlockStorage', 'IOMedia', 'hostWrite', 'VNOP'):
            self.assertNotIn(word, text)
        self.assertEqual(len(re.findall(r'\bpong_efs_read\(', text)), 2)  # declared, called
        self.assertIn('modemMode >= StageEfs ? efsStart() : nullptr', text)
        self.assertRegex(text, r'StageServices = 3, StageIpa, StageEfs, StageRadio, StageData')

    def test_nothing_personal_is_said(self):
        """No log or console line takes the EFS copy, a message, or an address."""
        for f in DRIVER.glob('*'):
            if f.suffix not in ('.h', '.cpp'):
                continue
            for call in re.findall(r'(?:IOLog|snprintf|say)\((.*?)\);', code(f.read_text()), re.S):
                for word in ('files.copy', 'files.shared', 'address', 'aid', 'dns', 'data', 'handle', 'apn', '.dv'):
                    self.assertIsNone(re.search(r'(?<![\w"])%s\b' % re.escape(word), re.sub(r'"[^"]*"', '""', call)), (f.name, word, call))


if __name__ == '__main__':
    unittest.main()
