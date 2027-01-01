#!/bin/bash
# usage: nm-link.sh OUT PLUGIN_DIR ADDON : link, sign and pack NativeMetal (recipe of boot-calls58); RustPacBoundary.o from the first port
set -eo pipefail; OUT=$1; PLG=$2; ADD=$3; B=$HOME/hakios/build; W=$B/gpu-user; MB=$B/nativemetal-mesa-ios; BNDL=$PLG/NativeAdrenoMetal.bundle
cp $B/nativemetal-pong-obj/RustPacBoundary.o $OUT/; cp "$B/nativemetal-95/$(head -1 $OUT/shim.txt)" $OUT/rust_pac_obj/alloc_shim.o; rm -f $OUT/libnative_metal_rust_deps.a
$B/compiler/toolchain/CommandLineTools/usr/bin/libtool -static -o $OUT/libnative_metal_rust_deps.a $OUT/rust_pac_obj/*.o 2>/dev/null
[ -d $PLG ] || cp -a $W/plugin-nativemetal $PLG
U=(); for s in _OBJC_{CLASS,METACLASS}_\$_{_MTLDevice,IOGPUMetalDevice,MTLFunctionReflection} _OBJC_CLASS_\$_{MTL4RenderPipelineDescriptor,MTL4TileRenderPipelineDescriptor,MTLIndirectInstanceAccelerationStructureDescriptor}; do U+=("-Wl,-U,$s"); done
F=$MB/src/freedreno; $W/bin/clang++ -target arm64e-apple-ios27.0 -isysroot $W/sdk -bundle "${U[@]}" -Wl,-install_name,@rpath/NativeAdrenoMetal.bundle/NativeAdrenoMetal -o $BNDL/NativeAdrenoMetal $OUT/*.o $OUT/libnative_metal_rust_deps.a \
 $F/ir3/libfreedreno_ir3.a $F/isa/libir3encode.a $F/isa/libir3decode.a $MB/src/compiler/isaspec/libisaspec.a $F/fdl/libfreedreno_layout.a $F/common/libfreedreno_common.a $MB/src/compiler/nir/libnir.a $MB/src/compiler/libcompiler.a $MB/src/util/libmesa_util.a $MB/src/util/libmesa_util_simd.a $MB/src/c11/impl/libmesa_util_c11.a $MB/src/util/blake3/libblake3.a \
 -framework Foundation -framework CoreFoundation -framework CoreGraphics -framework Metal -framework IOSurface -framework IOKit -lz
$W/sign-dl/apple-codesign-0.29.0-x86_64-unknown-linux-musl/rcodesign sign --binary-identifier dev.unixnu.diting.NativeAdrenoMetal $BNDL/NativeAdrenoMetal 2>&1 | tail -1
python3 - $PLG $ADD.gpu <<'EOF'
import struct, sys, zlib
from pathlib import Path
plg, out = map(Path, sys.argv[1:])
body = bytearray(); files = [p for p in sorted(plg.rglob('*')) if p.is_file()]
for p in files:
    nb = ('addons/' + p.relative_to(plg).as_posix()).encode() + b'\0'; data = p.read_bytes(); packed = zlib.compress(data, 9)
    body += struct.pack('<IIQQ', len(nb), 0o755 if p.name == 'NativeAdrenoMetal' else 0o644, len(data), len(packed)) + nb + bytes(-len(nb) % 8) + packed + bytes(-len(packed) % 8)
out.write_bytes(b'NGPUADD2' + struct.pack('<IIQ', len(files), 0, 24 + len(body)) + body); print(out, len(files), 'files')
EOF
cd $B; python3 UniXNU-pong/scripts/addon-add-dir.py $ADD.gpu $ADD preboot/Cryptexes/App ../ipsw/24B156/appos/y preboot cellfiles preboot/Cryptexes/App gnss/signed; rm $ADD.gpu; ls -la $ADD
