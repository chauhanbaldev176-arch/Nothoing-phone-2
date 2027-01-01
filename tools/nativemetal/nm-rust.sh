#!/bin/bash
# usage: nm-rust.sh SRC OUT : NativeMetal's Rust part for arm64e with signed pointers (recipe of boot-calls55/58)
set -eo pipefail
export PATH="$HOME/.cargo/bin:$PATH"; NM=$1; OUT=$2; T=$HOME/hakios/build/compiler; PAC=$NM/rust-arm64e-pac
rm -rf $OUT/rust_pac_bc $OUT/rust_pac_obj; mkdir -p $OUT/rust_pac_bc $OUT/rust_pac_obj; cd $NM
RUSTFLAGS="-C panic=abort -C save-temps --emit=llvm-bc" cargo +nightly rustc --offline --release --lib -p native-metal-v2-ffi --target arm64e-apple-ios -Z build-std=std,panic_abort -- --emit=llvm-bc 2>&1 | tail -n 12
new(){ find target/arm64e-apple-ios/release -name "$1-*.bc" ! -name "*.rcgu.bc" ! -name "*.no-opt.bc" ! -name "*.pre-lto.bc" -printf "%T@ %p\n" | sort -n | tail -1 | cut -d' ' -f2-; }
for c in addr2line adler2 alloc backend_xnu_adreno cfg_if compiler_builtins core gimli hashbrown libc memchr metal_plan miniz_oxide native_metal_schema object panic_abort rustc_demangle rustc_std_workspace_alloc rustc_std_workspace_core std std_detect unwind native_metal_v2_ffi; do
  bc=$(new $c); [ -n "$bc" ] || { echo "no bitcode for $c"; exit 1; }
  echo -n "$c "; $PAC $bc $OUT/rust_pac_bc/$c.bc; $T/build/bin/clang -target arm64e-apple-ios27.0 -O2 -DNDEBUG -w -c $OUT/rust_pac_bc/$c.bc -o $OUT/rust_pac_obj/$c.o
done
mv $OUT/rust_pac_obj/native_metal_v2_ffi.o $OUT/native_metal_v2_ffi.o
echo "allocator shim candidates:"; for o in $(find target/arm64e-apple-ios/release -name "native_metal_v2_ffi-*.rcgu.o"); do $T/build/bin/llvm-nm --no-llvm-bc -gU $o 2>/dev/null | grep -q "rust_alloc$" && echo $o; done | tee $OUT/shim.txt
