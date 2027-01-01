#!/bin/sh
# Builds pongpin for the phone (static arm64) and, for the test, for this PC. usage: build.sh OUTPUT-DIR
set -e
D=$(dirname "$0"); F="-O2 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -fno-builtin -nostdlib -static -fno-pie"
mkdir -p "$1"
gcc $F -no-pie -o "$1/pongpin-host" "$D/pongpin.c"
$HOME/hakios/build/hostenv.sh clang --target=aarch64-linux-gnu -I/usr/include -I/usr/include/x86_64-linux-gnu $F -fuse-ld=lld -Wl,--build-id=none -o "$1/pongpin" "$D/pongpin.c"
