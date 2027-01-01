#!/bin/sh
# Host tests: PongStageCore.h (C, with ASan/UBSan) and send.py. Nothing touches a phone.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/.." "$here/test_core.c" -o "$out/test_core"
"$out/test_core"
python3 -I "$here/test_send.py" -q
