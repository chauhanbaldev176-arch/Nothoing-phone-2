#!/bin/bash
# usage: build.sh OUT.dylib (unsigned). The compiler and SDK stubs are the GPU libraries' (tools as in docs/gpu-route.md).
set -euo pipefail
W=${GPU_USER:-$HOME/hakios/build/gpu-user}
D=$(dirname "$0")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
"$W/bin/clang++" -isysroot "$W/sdk" -std=c++17 -O2 -fblocks -fvisibility=hidden -Wall -Wextra -Werror -Wno-unused-parameter \
    -c -o "$T/gnss_device.o" "$D/gnss_device.cpp"
"$W/bin/clang++" -isysroot "$W/sdk" -std=c++17 -O2 -fobjc-arc -fblocks -fvisibility=hidden -Wall -Wextra -Werror -Wno-unused-parameter \
    -c -o "$T/gnss_xtra.o" "$D/gnss_xtra.mm"
"$W/bin/clang++" -isysroot "$W/sdk" -dynamiclib -Wl,-install_name,/System/Cryptexes/App/g \
    -framework Foundation -o "$1" "$T/gnss_device.o" "$T/gnss_xtra.o"
