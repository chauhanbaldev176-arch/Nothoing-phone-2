#!/usr/bin/env python3
"""Cross-build Diting's Metal objects for the selected 20G81, 22H374 or 24B156 guest.
Translator source must already contain the upstream NativeMetal bridge patches.
Output is a library only: no plugin publication or claim of acceleration.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'scripts'))
import pong_paths
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--translator',required=True,type=Path)
p.add_argument('--guest-build',choices=('20G81','22H374','24B156'),default='20G81')
p.add_argument('--core',type=Path,help='UniXNU core tree with scripts/rust-pac-rewrite.py (24B156)')
p.add_argument('--vulkan-include',type=Path,help='include directory of the prepared Mesa source (24B156)')
p.add_argument('--output-dir',required=True,type=Path)
p.add_argument('--developer-dir',type=Path,default=pong_paths.developer_dir())
a=p.parse_args();out=a.output_dir.resolve();out.mkdir(parents=True,exist_ok=True)
arm64e=a.guest_build=='24B156'
if arm64e and not (a.core and a.vulkan_include):p.error('24B156 needs --core and --vulkan-include')
parity=(a.translator/'.diting-parity.json').is_file()
if parity and a.guest_build=='20G81':raise SystemExit('The parity translator does not serve 20G81')
if arm64e and not parity:raise SystemExit('Prepare the translator with scripts/prepare-pong-metal-parity.py first')
if parity:
    # Newer than a translator tree prepared before them; scripts/prepare-pong-metal-parity.py applies them to a new one.
    for source,marker,name in (('stage_trace.rs','fn take_spent','0027-diting-encode-profile-and-compressed-targets.patch'),
                               ('render/deferral.rs','INLINE_SMALL_ENDS','0028-diting-small-encoder-ends-inline.patch'),
                               ('texture/heap.rs','DriverId::MESA_TURNIP','0030-turnip-heap-direct-and-no-tiled-dispatch.patch')):
        if marker not in (a.translator/'crates/metal2vulkan-runtime/src'/source).read_text():
            subprocess.run(['git','apply','--whitespace=nowarn',str(ROOT/'patches/metal2vulkan/parity114'/name)],cwd=a.translator,check=True)
    if 'QUALCOMM_VENDOR_ID' not in (a.translator/'crates/metal2vulkan/src/device/driver_facts.rs').read_text():
        subprocess.run(['git','apply','--whitespace=nowarn',str(ROOT/'patches/metal2vulkan/parity114/0029-turnip-dont-care-store.patch')],cwd=a.translator,check=True)
else:
    policy=a.translator/'crates/metal2vulkan-runtime/src/metal_level.rs'
    if 'IOS16_6_1' not in policy.read_text():
        subprocess.run(['git','apply',str(ROOT/'patches/metal2vulkan/0008-diting-ios16-20G81-policy.patch')],
            cwd=a.translator,check=True)
    surface=a.translator/'crates/metal2vulkan-runtime/src/buffer_texture.rs'
    if 'surface_row_padding' not in surface.read_text():
        subprocess.run(['git','apply',str(ROOT/'patches/metal2vulkan/0009-diting-owned-iosurface-row-padding.patch')],
            cwd=a.translator,check=True)
    if a.guest_build=='22H374' and 'IOS18_7_10' not in policy.read_text():
        subprocess.run(['git','apply',str(ROOT/'patches/metal2vulkan/0010-diting-ipados18-22H374-policy.patch')],cwd=a.translator,check=True)
    memory=a.translator/'crates/metal2vulkan-runtime/src/memory.rs'
    if 'fn trim_empty_blocks' not in memory.read_text():
        subprocess.run(['git','apply',str(ROOT/'patches/metal2vulkan/0011-diting-scoped-memory-pressure.patch')],cwd=a.translator,check=True)
    optimizations=[
     ('0012-data-a-live-final-pass-cache.patch','render_target.rs','struct KeptFinal'),
     ('0013-data-a-live-fewer-allocations-a-draw.patch','render_state.rs','struct PerViewport'),
     ('0015-data-a-live-draw-commands-kept.patch','render.rs','draw_commands: Option<DrawCommands>'),
     ('0016-data-a-live-draw-lists-kept.patch','tracker.rs','enum KeyUses'),
     ('0017-data-a-live-refuse-rebinds.patch','device/create.rs','pub refuse_rebinds: bool'),
     ('0018-data-a-live-tracker-key-map.patch','tracker.rs','inside: KeyMap<Class<K>, Vec<Entry>>'),
     ('0019-data-a-live-two-plane-shadow-as-it-lies.patch','texture/surface_two_planes.rs','Device::runtime_owner'),
     ('0020-upstream-alias-written-rows.patch','linear_plan.rs','policy == PaddedReadsPolicy::AliasWrites'),
     ('0021-upstream-tile-store-bounds.patch','linear_plan.rs','fn tile_store_fits('),
     ('0022-pong-narrow-extra-outputs.patch','../../metal2vulkan/src/pipeline/link/graphics.rs','(pong) Not past attachment 0'),
    ]
    for patch,source,marker in optimizations:
        text=(a.translator/'crates/metal2vulkan-runtime/src'/source).read_text()
        if marker not in text:
            subprocess.run(['git','apply','--whitespace=nowarn',str(ROOT/'patches/metal2vulkan'/patch)],cwd=a.translator,check=True)
minimum={'20G81':'16.6.1','22H374':'18.0','24B156':'27.0'}[a.guest_build]
optimize='-Os' if a.guest_build=='20G81' else '-O3'
target=('arm64e' if arm64e else 'arm64')+'-apple-ios'+minimum
rust_target=('arm64e' if arm64e else 'aarch64')+'-apple-ios'
env=dict(os.environ,DEVELOPER_DIR=str(a.developer_dir),IPHONEOS_DEPLOYMENT_TARGET=minimum)
sdk=subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],env=env,text=True).strip()
frontend=out/'DitingMetalFrontend.o'
cmd=['xcrun','clang++','-target',target,'-isysroot',sdk,
    *([] if a.guest_build=='20G81' else ['-DDITING_GUEST_'+a.guest_build+'=1']),
    '-std=c++17','-fobjc-arc','-fblocks',optimize,'-Wall','-Wextra','-Werror',
    '-Wno-deprecated-declarations','-I'+str(ROOT/'drivers/DitingMetal'),
    '-c',str(ROOT/'drivers/DitingMetal/NativeBridgeMetalFrontend.mm'),'-o',str(frontend)]
subprocess.run(cmd,env=env,check=True)
manifest=out/'Cargo.toml'
manifest.write_text('\n'.join([
    '[package]','name="diting-metal-bridge"','version="0.1.0"','edition="2024"','rust-version="1.98"','[workspace]',
    '[lib]','crate-type=["staticlib"]','path='+json.dumps(str(ROOT/'drivers/DitingMetal/bridge/lib.rs')),
    '[features]','ipados18=[]','[dependencies]',
    'metal2vulkan={path='+json.dumps(str(a.translator/'crates/metal2vulkan'))+',features=["ash"]}',
    'metal2vulkan-runtime={path='+json.dumps(str(a.translator/'crates/metal2vulkan-runtime'))+'}',
    'libc="0.2"','sha2={version="0.10",features=["asm"]}','[profile.release]','panic="unwind"','debug=0','lto="fat"','codegen-units=1','',
]))
env['PATH']=os.pathsep.join(p for p in (str(Path.home()/'.cargo/bin'), pong_paths.extra_path(), env['PATH']) if p)
scanout=out/'scanout_convert.air'
subprocess.run([pong_paths.tool('llvm-as','DITING_LLVM_AS',('/opt/local/bin/llvm-as-mp-18',)),str(ROOT/'drivers/DitingMetal/shaders/scanout_convert.ll'),'-o',str(scanout)],check=True)
env['NMB_SCANOUT_AIR']=str(scanout)
env['NMB_RUNTIME_ID']='624bab3918de5b978e1101517abca2b4fa426565-diting22H374-1'
env['SDKROOT']=sdk
env['RUSTFLAGS']='-C link-arg=-miphoneos-version-min='+minimum
cargo=['cargo','build','--release','--manifest-path',str(manifest),
    '--target',rust_target,'--target-dir',str(out/'target')]
if a.guest_build!='20G81':cargo+=['--features','ipados18']
if arm64e:
    # arm64e has no prebuilt std: build it from rust-src.
    cargo[1:1]=['+1.98.0','-Z','build-std=std,panic_unwind']
    env['RUSTC_BOOTSTRAP']='1'
with (out/'cargo-build.log').open('w') as log:
    r=subprocess.run(cargo,env=env,stdout=log,stderr=subprocess.STDOUT)
if r.returncode:raise SystemExit('Rust bridge build failed: '+str(out/'cargo-build.log'))
archive=out/'target'/rust_target/'release/libditing_metal_bridge.a'
pac=[]
if arm64e:
    # rustc signs no pointers: callbacks handed to C go through RustPacBoundary.c, and rust-pac-rewrite.py fixes the calls after the link.
    renames=('_pthread_create','__tlv_atexit','_atexit','___cxa_atexit','__dyld_register_func_for_add_image','__Unwind_Backtrace','_dlsym')
    signed=out/'libditing_metal_bridge_pac.a'
    subprocess.run([pong_paths.tool('llvm-objcopy'),*['--redefine-sym='+name+'=_nmb_pac_'+name.lstrip('_') for name in renames],
        str(archive),str(signed)],check=True)
    archive=signed
    boundary=out/'RustPacBoundary.o'
    subprocess.run(['xcrun','clang','-target',target,'-isysroot',sdk,'-O2','-Wall','-Wextra','-Werror','-std=c11','-I'+str(a.vulkan_include),
        '-c',str(ROOT/'drivers/DitingMetal/bridge/RustPacBoundary.c'),'-o',str(boundary)],env=env,check=True)
    pac=[str(boundary),'-Wl,-map,'+str(out/'DitingMetalBridge.map')]
library=out/'DitingMetalBridge.dylib'
link=['xcrun','clang++','-target',target,'-isysroot',sdk,
    '-dynamiclib','-Wl,-install_name,@rpath/DitingMetalBridge.dylib',
    str(frontend),'-Wl,-force_load,'+str(archive),*pac,
    '-framework','Foundation','-framework','Metal','-framework','IOSurface',
    '-framework','QuartzCore','-framework','CoreGraphics','-liconv','-lresolv',
    '-o',str(library)]
with (out/'link.log').open('w') as log:
    r=subprocess.run(link,env=env,stdout=log,stderr=subprocess.STDOUT)
if r.returncode:raise SystemExit('Metal dylib link failed: '+str(out/'link.log'))
if arm64e:
    subprocess.run([sys.executable,str(a.core/'scripts/rust-pac-rewrite.py'),str(library),str(out/'DitingMetalBridge.map'),archive.name],check=True)
report=dict(frontend=str(frontend),archive=str(archive),library=str(library),
    deployment=minimum,guest=a.guest_build,device_extent={'20G81':528,'22H374':600,'24B156':None}[a.guest_build],automatic_publication=False,
    hardware_acceleration=False,commands=[cmd,cargo,link],
    runtime_format_policy=a.guest_build+' guest format metadata; Vulkan capabilities; no Apple heap/compression assumptions',
    image_verification='skipped by request')
(out/'build-report.json').write_text(json.dumps(report,indent=2)+'\n')
print(report['library'])
