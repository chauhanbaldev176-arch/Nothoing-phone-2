#!/bin/bash
# usage: build.sh OUT (unsigned Mach-O executable). Uses the GPU toolchain and SDK stubs.
# Generates a temporary CoreLocation stub dylib (Linux ld64 does not read .tbd files).
set -euo pipefail
W=${GPU_USER:-$HOME/hakios/build/gpu-user}
D=$(dirname "$0")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
python3 "$D/../sdk-stubs.py" "$W/sdk" "$T" CoreLocation \
    --clang $HOME/hakios/build/compiler/build/bin/clang \
    --ld $HOME/hakios/build/compiler/toolchain/CommandLineTools/usr/bin/ld \
    --ios 27.0 >/dev/null
"$W/bin/clang" -isysroot "$W/sdk" -O2 -fobjc-arc -fblocks -Wall -Wextra -Werror -Wno-unused-parameter \
    -c -o "$T/locsim.o" "$D/locsim.m"
"$W/bin/clang" -isysroot "$W/sdk" -F "$T/System/Library/Frameworks" \
    -framework Foundation -framework CoreLocation -o "$1" "$T/locsim.o"
