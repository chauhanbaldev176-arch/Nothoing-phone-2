#!/usr/bin/env python3
"""Pruned iOS 27 root for pong's RAM-only boot (design: work/ram-boot-design.md).

Merges the extracted OS tree, the SystemOS tree over it (diting mounts SystemOS as a union over /,
so the upper layer wins) and AppOS's staged_system_apps into /Applications, then drops what the
first boot does not need. Writes:
  OUT/root/           the merged, pruned tree (hard links into the inputs where possible)
  OUT/manifest.json   every dropped path with its size and rule, the kept total, the budget check
  OUT/owners.txt      mode, uid, gid, path, link target from the disks' listings (7z l -slt), for mkapfs.py
  OUT/root.apfs       with --image: the volume, zlib compressed (mkapfs.py)

usage: mkramroot.py --os DIR|IMG --systemos DIR|IMG [--appos DIR|IMG] --out DIR [--budget-mib N]
                    [--listing OS.slt --listing SYSTEMOS.slt] [--image]
       mkramroot.py --self-test
Inputs that are files are extracted with `7z x` into OUT/extract/NAME first.
"""
import argparse
import json
import os
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OS_UUID = '2913A3C9-CACD-44DB-A47E-90F19C3610A5'      # the IPSW's OS volume: the kernel publishes it to launchd
# Apps nothing at first boot needs (HakiOS mkimage26 PRUNED_APPS, plus poster apps by suffix).
PRUNED_APPS = {'Podcasts', 'Maps', 'Freeform', 'Music', 'Books', 'Setup', 'Journal', 'Bridge', 'Fitness',
               'SOSBuddy', 'Diagnostics', 'DiagnosticsService', 'SequoiaTranslator', 'Games', 'AppleTV',
               'News', 'ContinuityCaptureShieldUI', 'CompanionSetup', 'HDSViewService', 'HeadphoneProxService', 'GameCenterWidgets',
               'Enhanced Logging', 'SupportFlow', 'ClarityCamera', 'Feedback Assistant iOS'}
# Whole subtrees that cannot work on pong or are not needed for SpringBoard/Settings/Wi-Fi/battery/GPU.
PRUNED_PATHS = ('System/Library/CoreServices/RawCamera.bundle/RawSFD/',
                'System/Library/CoreServices/RawCameraSupport.bundle/PlugIns.assets',
                'System/Library/Isp/', 'System/Library/DriverExtensions/',
                'System/Library/Messages/iMessageBalloons/ASMessagesProvider.bundle/',
                'System/Library/Fonts/AppFonts/', 'System/Library/LinguisticData/',
                'System/Library/PreinstalledAssetsV2/', 'System/Library/NanoTimeKit/',
                'System/Library/AccessibilityBundles/', 'System/Library/ScreenReader/',
                'System/Library/VideoProcessors/', 'System/Library/ProductDocuments/',
                'System/Library/Carrier Bundles/', 'usr/share/tokenizer/', 'usr/share/mecabra/',
                'usr/standalone/', 'Library/Ringtones/', 'System/Library/ImagingNetworks/', 'System/Library/Pearl/',
                'System/Library/Photos/', 'System/Library/Health/Assets/FitnessUIAssets.bundle/',
                'System/Library/Audio/UISounds/nano/', 'System/Library/Audio/Tunings/', 'Library/Audio/Tunings/AID8022/AU/weights/',
                'Library/Audio/Tunings/Generic/AU/weights/', 'System/Library/Assistant/', 'System/Library/AppPlaceholders/',
                'System/Library/NanoPreferenceBundles/', 'System/Library/Display/', 'private/var/staged_system_apps/')
PRUNED_FRAMEWORK_RESOURCES = ('System/Library/PrivateFrameworks/iWorkImport.framework/',
                              'System/Library/PrivateFrameworks/IntelligenceFlowPlannerSupport.framework/',
                              'System/Library/PrivateFrameworks/CameraEffectsKit.framework/')
# GPU is wanted natively, so .metallib stays except the ML/tools ones (mkimage26 METAL_LEFT_OUT).
METAL_LEFT_OUT = ('System/Library/PrivateFrameworks/GESS.framework/', 'System/Library/PrivateFrameworks/Espresso.framework/',
                  'System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSNDArray.framework/',
                  'System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSNeuralNetwork.framework/',
                  'System/Library/PrivateFrameworks/GPUToolsReplay.framework/',
                  'System/Library/CoreImage/PortraitFilters.cifilter/')
DYLD_DROP_SUFFIX = ('.symbols', '.atlas')     # dyld never maps these
STAGED = 'private/var/staged_system_apps/'    # iOS installs these on the first boot; here a few are system apps
STAGED_APPS = {'Calculator', 'MobileTimer', 'MobileCal', 'MobileNotes', 'Camera', 'Photos', 'Weather', 'Reminders'}
KEPT_FILES = {'System/Library/UserNotifications/Bundles/com.apple.safetyalerts.gen.bundle/Info.plist',
              'System/Library/PrivateFrameworks/AppIntentSchemas.framework/AppIntentSchemas.sqlite',
              'System/Library/Frameworks/QuartzCore.framework/default.metallib'}
LANG_KEEP = {'en', 'Base', 'English', 'en_US', 'en_GB'}
ML_SUFFIX = ('.mlmodelc', '.espresso.net', '.espresso.weights', '.hwx')    # .hwx: Apple neural engine code
MEDIA_SUFFIX = ('.mov', '.mp4', '.m4a', '.wav', '.pcm', '.usdz', '.scnz', '.reality', '.heic', '.art', '.caar', '.ktx', '.rtlib', '.caf', '.ir',
                '.dat', '.bin', '.vfxz-world', '.weights', '.msgpack', '.tbz2', '.sdict')
FRAMEWORKS = ('System/Library/Frameworks/', 'System/Library/PrivateFrameworks/')
FRAMEWORK_MAX = 4 << 20                       # a framework's single resource; its code is in the dyld cache
FRAMEWORK_KEEP = ('/SFSymbols.framework/', '/ChatKit.framework/', '/TextInputUI.framework/', '/CoreEmoji.framework/',
                  '/CFNetwork.framework/', '/MobileIcons.framework/', '/ProgressUI.framework/')
FONT_MAX = 25 << 20
FONT_KEEP = ('System/Library/Fonts/CoreAddition/AppleColorEmoji-160px.ttc',)


def rule(rel, size=0):
    """the reason rel is dropped, or None to keep it"""
    if rel in KEPT_FILES:
        return None
    parts = rel.split('/')
    if parts[0] == 'Applications' and len(parts) > 1:
        app = parts[1]
        if app.endswith('PosterApp.app') or app[:-4] in PRUNED_APPS:
            return 'app'
    if rel.startswith(PRUNED_PATHS) or (rel + '/').startswith(PRUNED_PATHS):
        return 'path'
    if rel.startswith(PRUNED_FRAMEWORK_RESOURCES) and not rel.endswith(('/Info.plist', '/')):   # files only: Info.plist stays
        return 'framework-resources'
    if rel.startswith(METAL_LEFT_OUT) and rel.endswith('.metallib'):
        return 'metallib-ml'
    if 'com.apple.dyld/' in rel and rel.endswith(DYLD_DROP_SUFFIX):
        return 'dyld-symbols'
    for p in parts:
        if p.endswith('.lproj') and p[:-6] not in LANG_KEEP:
            return 'lproj'
        if p.endswith(ML_SUFFIX):
            return 'ml-model'
    low = rel.lower()
    if rel.startswith('System/Library/Fonts/') and size > FONT_MAX and rel not in FONT_KEEP:
        return 'big-font'
    if rel.startswith(FRAMEWORKS):
        if low.endswith(MEDIA_SUFFIX) and not any(k in '/' + rel for k in FRAMEWORK_KEEP):
            return 'media'
        if 'binaryarchive' in low and low.endswith('.metallib'):
            return 'metallib-apple-gpu'
        program = '.' not in parts[-1] or any(p in ('XPCServices', 'Support', 'Helpers') for p in parts)
        if size > FRAMEWORK_MAX and not program and not low.endswith(('.loctable', '.metallib')) and not any(k in '/' + rel for k in FRAMEWORK_KEEP):
            return 'big-resource'
    if rel.startswith(('Applications/', 'System/Library/')) and low.endswith(('.mov', '.mp4', '.usdz', '.reality')):
        return 'media'
    return None


def trim_loctable(src, dst):
    """write src's English/Base localizations to dst; False if src is not a loctable plist"""
    try:
        with open(src, 'rb') as f:
            table = plistlib.load(f)
    except Exception:
        return False
    if not isinstance(table, dict):
        return False
    kept = {k: v for k, v in table.items() if k in LANG_KEEP or k.startswith('Loc')}
    with open(dst, 'wb') as f:
        plistlib.dump(kept, f, fmt=plistlib.FMT_BINARY)
    shutil.copystat(src, dst)
    return True


def job_programs(root):
    """executables named by launchd jobs: never dropped (a job without its program leaves clients waiting)"""
    keep = set()
    for d in ('System/Library/LaunchDaemons', 'System/Library/LaunchAgents'):
        full = os.path.join(root, d)
        if not os.path.isdir(full):
            continue
        for name in os.listdir(full):
            try:
                with open(os.path.join(full, name), 'rb') as f:
                    job = plistlib.load(f)
            except Exception:
                continue
            prog = job.get('Program') or (job.get('ProgramArguments') or [None])[0]
            if isinstance(prog, str) and prog.startswith('/'):
                keep.add(prog.lstrip('/'))
    return keep


def place(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.lexists(dst):
        os.remove(dst)          # union: the upper layer replaces the lower one's file
    if os.path.islink(src):
        os.symlink(os.readlink(src), dst)
        return
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def merge(layers, out):
    """copy layers (list of (src_dir, dest_prefix)) into out, later layers over earlier ones"""
    for src, prefix in layers:
        for dp, dns, fns in os.walk(src):
            rel_dir = os.path.relpath(dp, src)
            for dn in dns:                    # keep empty dirs and dir symlinks
                s = os.path.join(dp, dn)
                d = os.path.normpath(os.path.join(out, prefix, rel_dir, dn))
                if os.path.islink(s):
                    place(s, d)
                else:
                    if os.path.islink(d) or os.path.isfile(d):    # a file: what 7z leaves for a link it refused
                        os.remove(d)
                    os.makedirs(d, exist_ok=True)
            for fn in fns:
                place(os.path.join(dp, fn), os.path.normpath(os.path.join(out, prefix, rel_dir, fn)))


def prune(root):
    """drop by rule() in place; returns (dropped list, kept bytes, loctable bytes saved)"""
    protect = job_programs(root)
    dropped, kept, saved = [], 0, 0
    for dp, dns, fns in os.walk(root, topdown=True):
        rel_dir = os.path.relpath(dp, root)
        rel_dir = '' if rel_dir == '.' else rel_dir + '/'
        for dn in list(dns):
            rel = rel_dir + dn
            why = rule(rel + '/') if not os.path.islink(os.path.join(dp, dn)) else None
            if why and not any(p.startswith(rel + '/') for p in protect | KEPT_FILES):
                size = tree_size(os.path.join(dp, dn))
                dropped.append({'path': rel + '/', 'bytes': size, 'rule': why})
                shutil.rmtree(os.path.join(dp, dn))
                dns.remove(dn)
        for fn in fns:
            full = os.path.join(dp, fn)
            rel = rel_dir + fn
            size = os.lstat(full).st_size
            why = None if rel in protect else rule(rel, size)
            if why:
                dropped.append({'path': rel, 'bytes': size, 'rule': why})
                os.remove(full)
                continue
            if fn.endswith('.loctable') and not os.path.islink(full):
                tmp = full + '.trim'
                if trim_loctable(full, tmp):
                    os.replace(tmp, full)     # replaces the hard link, the input is not written through
                    saved += size - os.path.getsize(full)
                    size = os.path.getsize(full)
            kept += size
    return dropped, kept, saved


def entries(listing):
    """(path, st_mode, uid, gid, link target) of every entry of a `7z l -slt` listing"""
    e = {}
    with open(listing, errors='surrogateescape') as f:
        for line in list(f) + ['\n']:
            key, sep, value = line.rstrip('\n').partition(' = ')
            if sep:
                e.setdefault(key, value)
            elif line == '\n':
                kind = {'-': stat.S_IFREG, 'd': stat.S_IFDIR, 'l': stat.S_IFLNK}.get(e.get('Mode', '?')[:1])
                if kind and 'User ID' in e:
                    text, mode = e['Mode'], kind
                    for i, c in enumerate(text[1:10]):
                        mode |= 0o400 >> i if c in 'rwxst' else 0
                        mode |= {2: 0o4000, 5: 0o2000, 8: 0o1000}.get(i, 0) if c in 'sStT' else 0
                    yield e['Path'], mode, int(e['User ID']), int(e['Group ID']), e.get('Symbolic Link', '')
                e = {}


def owners(root, listings, out):
    """write the manifest and make the links 7z refused ("dangerous link": it leaves an empty file or nothing)"""
    lines, made = {}, 0
    for listing in listings:
        for path, mode, uid, gid, target in entries(listing):
            if path.startswith(STAGED):
                path = 'Applications/' + path[len(STAGED):]
            full = os.path.join(root, path)
            if stat.S_ISLNK(mode):
                if not os.path.isdir(os.path.dirname(full)) or os.path.isdir(full) and not os.path.islink(full):
                    continue                  # dropped with its folder, or SystemOS has the real folder
                if os.path.lexists(full) and not os.path.islink(full):
                    if os.path.getsize(full):
                        continue
                    os.remove(full)
                if not os.path.lexists(full):
                    os.symlink(target, full)
                    made += 1
            elif not os.path.lexists(full) or stat.S_IFMT(os.lstat(full).st_mode) != stat.S_IFMT(mode):
                continue
            lines[path] = f'{mode:o}\t{uid}\t{gid}\t{path}' + (f'\t{target}' if stat.S_ISLNK(mode) else '')
    with open(out, 'w', errors='surrogateescape') as f:
        f.write('\n'.join(lines.values()) + '\n')
    return len(lines), made


def tree_size(path):
    return sum(os.lstat(os.path.join(dp, f)).st_size for dp, _, fs in os.walk(path) for f in fs)


def tree_of(arg, work, name):
    if os.path.isdir(arg):
        return arg
    # shortcut: 7z reads HFS/APFS dmgs but loses xattrs/compression flags; use apfs-fuse/ipsw for a faithful extract later
    dest = os.path.join(work, 'extract', name)
    os.makedirs(dest, exist_ok=True)
    subprocess.run(['7z', 'x', '-y', '-snl', '-o' + dest, arg], check=True, stdout=subprocess.DEVNULL)
    return dest


def build(os_in, sys_in, app_in, out, budget_mib, listings=(), image=False):
    root = os.path.join(out, 'root')
    if os.path.exists(root):
        raise SystemExit(f'{root} exists; give an empty --out')
    layers = [(tree_of(os_in, out, 'os'), ''), (tree_of(sys_in, out, 'systemos'), '')]
    if app_in:
        app = tree_of(app_in, out, 'appos')
        staged = os.path.join(app, 'private/var/staged_system_apps')
        layers.append((staged if os.path.isdir(staged) else app, 'Applications'))
    staged = os.path.join(layers[0][0], STAGED)
    for app in sorted(STAGED_APPS):
        if os.path.isdir(f'{staged}{app}.app'):
            layers.insert(1, (f'{staged}{app}.app', f'Applications/{app}.app'))
    merge(layers, root)
    for must in ('sbin/launchd', 'usr/lib/dyld'):
        if not os.path.lexists(os.path.join(root, must)):
            print(f'warning: {must} missing from the merged tree', file=sys.stderr)
    dropped, kept, saved = prune(root)
    by_rule = {}
    for d in dropped:
        by_rule[d['rule']] = by_rule.get(d['rule'], 0) + d['bytes']
    manifest = {'kept_bytes': kept, 'dropped_bytes': sum(d['bytes'] for d in dropped),
                'loctable_bytes_saved': saved, 'dropped_by_rule': by_rule,
                'budget_mib': budget_mib, 'fits_budget': kept <= budget_mib << 20,
                'inputs': {'os': os_in, 'systemos': sys_in, 'appos': app_in}, 'dropped': dropped}
    volume = 'System=' + root
    if listings:
        names = os.path.join(out, 'owners.txt')
        manifest['owners'], manifest['links_made'] = owners(root, listings, names)
        volume += ',manifest=' + names
    if image:
        image = os.path.join(out, 'root.apfs')
        subprocess.run([sys.executable, os.path.join(HERE, 'mkapfs.py'), '-z', '-o', image, volume + ',uuid=' + OS_UUID], check=True)
        manifest['image'] = image
        manifest['image_bytes'] = os.path.getsize(image)
        manifest['fits_budget'] = manifest['image_bytes'] <= budget_mib << 20
    with open(os.path.join(out, 'manifest.json'), 'w') as f:
        json.dump(manifest, f, indent=1)
    return manifest


def self_test():
    with tempfile.TemporaryDirectory() as t:
        def mk(rel, data=b'x' * 100):
            p = os.path.join(t, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as f:
                f.write(data)
        mk('os/sbin/launchd'); mk('os/usr/lib/dyld')
        mk('os/System/Library/CoreServices/SystemVersion.plist', b'old')
        mk('os/Applications/Podcasts.app/Podcasts')
        mk('os/Applications/KaleidoscopePosterApp.app/x')
        mk('os/Applications/Preferences.app/fr.lproj/a.strings')
        mk('os/Applications/Preferences.app/en.lproj/a.strings')
        mk('os/System/Library/Isp/fw.bin')
        mk('os/private/var/db/kept'); mk('os/private/var/staged_system_apps/Maps.app/Maps')
        mk('os/System/Library/Frameworks/F.framework/big.bin', b'x' * (5 << 20)); mk('os/System/Library/PrivateFrameworks/P.framework/model.hwx')
        os.makedirs(t + '/os/System/Library/Frameworks', exist_ok=True); os.symlink('../../Cryptexes/W', t + '/os/System/Library/Frameworks/WebKit.framework')
        mk('sys/System/Library/Frameworks/WebKit.framework/Info.plist')
        mk('os/System/Library/Frameworks/JavaScriptCore.framework', b''); mk('sys/System/Library/Frameworks/JavaScriptCore.framework/Info.plist')
        mk('os/System/Library/PrivateFrameworks/AppIntentSchemas.framework/AppIntentSchemas.sqlite')
        mk('os/System/Library/PrivateFrameworks/CameraEffectsKit.framework/Info.plist')
        mk('os/System/Library/PrivateFrameworks/CameraEffectsKit.framework/big.dat')
        mk('os/System/Library/PrivateFrameworks/Espresso.framework/default.metallib')
        mk('os/System/Library/Frameworks/QuartzCore.framework/default.metallib')
        mk('os/System/Library/Isp/keepme')     # named by a job below: must survive
        job = plistlib.dumps({'Label': 'x', 'ProgramArguments': ['/System/Library/Isp/keepme']})
        mk('os/System/Library/LaunchDaemons/x.plist', job)
        loc = plistlib.dumps({'en': {'k': 'v'}, 'fr': {'k': 'w' * 1000}, 'LocProvenance': {}}, fmt=plistlib.FMT_BINARY)
        mk('os/System/Library/Foo.framework/Localizable.loctable', loc)
        mk('sys/System/Library/CoreServices/SystemVersion.plist', b'new')
        mk('sys/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e')
        mk('sys/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e.symbols')
        mk('app/private/var/staged_system_apps/MobileSafari.app/MobileSafari')
        os.symlink('../usr/lib', os.path.join(t, 'os/libl'))
        mk('os/private/var/staged_system_apps/Calculator.app/Calculator')
        mk('os/etc', b'')                       # what 7z leaves for a link that leads out
        entry = 'Path = {}\nMode = {}\nUser ID = {}\nGroup ID = 80\nSymbolic Link = {}\n\n'
        mk('os.slt', ''.join(entry.format(*e) for e in (
            ('etc', 'lrwxr-xr-x', 0, 'private/etc'), ('sbin', 'drwxr-xr-x', 0, ''), ('sbin/launchd', '-rwsr-xr-x', 0, ''),
            ('System/Library/Frameworks/WebKit.framework', 'lrwxr-xr-x', 0, '../../Cryptexes/W'),
            ('gone/link', 'lrwxr-xr-x', 0, 'x'), ('private/var/staged_system_apps/Calculator.app', 'drwxrwxr-x', 501, ''))).encode())
        m = build(t + '/os', t + '/sys', t + '/app', t + '/out', 8, [t + '/os.slt'], True)
        r = t + '/out/root/'
        ex = lambda p: os.path.lexists(r + p)
        assert open(r + 'System/Library/CoreServices/SystemVersion.plist', 'rb').read() == b'new'   # union order
        assert ex('sbin/launchd') and ex('Applications/MobileSafari.app/MobileSafari')
        assert not ex('Applications/Podcasts.app') and not ex('Applications/KaleidoscopePosterApp.app')
        assert not ex('Applications/Preferences.app/fr.lproj') and ex('Applications/Preferences.app/en.lproj/a.strings')
        assert not ex('System/Library/Isp/fw.bin') and ex('System/Library/Isp/keepme')
        assert ex('private/var/db/kept') and not ex('private/var/staged_system_apps/Maps.app')     # Data's template stays
        assert not ex('System/Library/Frameworks/F.framework/big.bin') and not ex('System/Library/PrivateFrameworks/P.framework/model.hwx')
        assert os.path.isfile(r + 'System/Library/Frameworks/JavaScriptCore.framework/Info.plist')
        assert os.path.isfile(r + 'System/Library/Frameworks/WebKit.framework/Info.plist') and not os.path.islink(r + 'System/Library/Frameworks/WebKit.framework')
        assert ex('System/Library/PrivateFrameworks/AppIntentSchemas.framework/AppIntentSchemas.sqlite')
        assert ex('System/Library/PrivateFrameworks/CameraEffectsKit.framework/Info.plist')
        assert not ex('System/Library/PrivateFrameworks/CameraEffectsKit.framework/big.dat')
        assert not ex('System/Library/PrivateFrameworks/Espresso.framework/default.metallib')
        assert ex('System/Library/Frameworks/QuartzCore.framework/default.metallib')
        assert ex('System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e')
        assert not ex('System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e.symbols')
        assert os.path.islink(r + 'libl')
        lt = plistlib.load(open(r + 'System/Library/Foo.framework/Localizable.loctable', 'rb'))
        assert set(lt) == {'en', 'LocProvenance'} and m['loctable_bytes_saved'] > 0
        assert plistlib.loads(loc)['fr']                     # the input file was not trimmed in place
        assert len(plistlib.load(open(t + '/os/System/Library/Foo.framework/Localizable.loctable', 'rb'))) == 3
        assert m['fits_budget'] and m['dropped_bytes'] > 0 and json.load(open(t + '/out/manifest.json'))['dropped']
        assert os.readlink(r + 'etc') == 'private/etc' and ex('Applications/Calculator.app/Calculator')
        assert open(t + '/out/owners.txt').read().splitlines() == [
            '120755\t0\t80\tetc\tprivate/etc', '40755\t0\t80\tsbin', '104755\t0\t80\tsbin/launchd',
            '40775\t501\t80\tApplications/Calculator.app']
        assert m['image_bytes'] == os.path.getsize(t + '/out/root.apfs')
    print('self-test: PASS')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--os'); ap.add_argument('--systemos'); ap.add_argument('--appos')
    ap.add_argument('--out'); ap.add_argument('--budget-mib', type=int, default=3584)
    ap.add_argument('--listing', action='append', default=[], help='7z l -slt of the OS disk, then of SystemOS')
    ap.add_argument('--image', action='store_true', help='pack OUT/root.apfs')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not (a.os and a.systemos and a.out):
        ap.error('--os, --systemos and --out are required')
    m = build(a.os, a.systemos, a.appos, a.out, a.budget_mib, a.listing, a.image)
    print(json.dumps({k: v for k, v in m.items() if k != 'dropped'}, indent=1))
    return 0 if m['fits_budget'] else 1


if __name__ == '__main__':
    sys.exit(main())
