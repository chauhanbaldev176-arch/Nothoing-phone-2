#!/bin/bash
# usage: nm-cpp.sh SRC OUT [FILE...] : NativeMetal's C++/ObjC objects (recipe of boot-calls58); FILE = stem, default all
NM=$1; OUT=$2; shift 2; B=$HOME/hakios/build; W=$B/gpu-user; MESA=$W/mesa; MB=$B/nativemetal-mesa-ios
CC="$W/bin/clang++ -target arm64e-apple-ios27.0 -isysroot $W/sdk -std=c++20 -DNDEBUG $NMFLAGS"
P="-I$NM/schema/include -I$NM/cpp/pm4-a740/include -I$NM/cpp/pm4-a740/third_party/mesa-registers/generated -I$NM/cpp/air-to-nir/include"
A="-DNM_AIR_HAS_MESA=1 -DHAVE_FUNC_ATTRIBUTE_PACKED=1 -I$NM/schema/include -I$NM/cpp/air-to-nir/include -I$NM/cpp/air-to-nir/src"
for d in include src src/compiler src/compiler/nir src/freedreno src/freedreno/common src/freedreno/ir3 src/freedreno/registers; do A="$A -I$MESA/$d"; done
for d in src src/util src/util/format src/compiler src/compiler/nir src/freedreno src/freedreno/common src/freedreno/ir3 src/freedreno/isa src/freedreno/registers src/freedreno/registers/adreno; do A="$A -I$MB/$d"; done
one(){ case $1 in
  pm4_*) $CC -O1 $P -w -c $NM/cpp/pm4-a740/src/${1#pm4_}.cpp -o $OUT/$1.o;;
  air_*) $CC -O1 $A -w -c $NM/cpp/air-to-nir/src/${1#air_}.cpp -o $OUT/$1.o;;
  compiler_shim) $CC -O1 -I$NM/schema/include -I$NM/cpp/compiler-shim/include -w -c $NM/cpp/compiler-shim/src/compiler_shim.cpp -o $OUT/$1.o;;
  NativeAdrenoMetalV2) $CC -fobjc-arc -fblocks -O1 -include $NM/objc/NativeAdrenoMetalV2/nativemetal_sdk16_compat.h $P -I$NM/cpp/compiler-shim/include -I$NM/objc/NativeAdrenoMetalV2 -w -c $NM/objc/NativeAdrenoMetalV2/$1.mm -o $OUT/$1.o;;
  pong_*) $CC -fobjc-arc -fblocks -O2 -I$HOME/hakios/pong-ios27/drivers/DitingMetal -c $NM/objc/NativeAdrenoMetalV2/$1.mm -o $OUT/$1.o;;
 esac; echo "$1 rc=$?"; }
[ $# -gt 0 ] || set -- pm4_descriptors_a740 pm4_ubwc_a740 pm4_gmem_a740 pm4_ib_writer pm4_sysmem_3d pm4_emitter compiler_shim air_air_cache air_air_metadata air_bitcode_reader air_mtlb_parser air_ir3_pipeline air_air_to_nir_cabi air_air_to_nir pong_dynamic_island pong_scanout_loop NativeAdrenoMetalV2
export -f one; export NM OUT CC P A; printf '%s\n' "$@" | xargs -P 2 -I{} bash -c 'one {}'
