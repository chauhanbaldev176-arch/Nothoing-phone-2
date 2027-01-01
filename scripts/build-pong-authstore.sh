#!/usr/bin/env bash
# Cross-compile UniXNU/AppleAuthStore (Apple ID, iCloud, APNs, App Store) on Linux for iOS 27.2.1 (24B156).
#
# Usage:
#   scripts/build-pong-authstore.sh --fetch       # clone pinned UniXNU/AppleAuthStore
#   scripts/build-pong-authstore.sh [OUTDIR]      # default ~/hakios/build/authstore
#
# Environment overrides:
#   UNIXNU_TOOLCHAIN       Linux clang/llvm toolchain dir (default: ~/hakios/toolchain or /opt/unixnu-linux)
#   PONG_LINKER            cctools/ld64 prefix bin dir (default: $UNIXNU_TOOLCHAIN/linker/prefix/bin or $UNIXNU_TOOLCHAIN/bin)
#   IOS_SDK                iOS SDK path (required for build; e.g. iPhoneOS16.5.sdk)
#   DITING_CODESIGN        codesign-compatible signer binary (default: codesign in PATH)
#   PONG_AUTHSTORE_SOURCES AppleAuthStore checkout dir (default: ~/hakios/refs/AppleAuthStore)
#   AUTHSTORE_PAGESIZE     4096 or 16384 (default: 16384 for 24B156 arm64e)
#   AUTHSTORE_STOREFRONT   signed-out App Store storefront (default: 143441-1,29 US English)
#
# Outputs:
#   OUTDIR/auth-lib/libunixnu_apple_auth_store.dylib  -> /usr/lib/libunixnu_apple_auth_store.dylib
#   OUTDIR/auth-bin/unixnu-anisetted                  -> /usr/libexec/unixnu-anisetted
#   OUTDIR/auth-bin/unixnu-nacd                       -> /usr/libexec/unixnu-nacd
#   OUTDIR/auth-bin/unixnu-sapd                       -> /usr/libexec/unixnu-sapd
#   OUTDIR/auth-bin/unixnu-fp-engines/{libCoreFP.so,libstoreapi.so,AOSKit_x86_64.zlib}
#   OUTDIR/plists/org.unixnu.{anisetted,nacd,sapd}.plist
#   OUTDIR/hashes                                     -> CDHashes for --trust-binary
set -euo pipefail

REPO=https://github.com/UniXNU/AppleAuthStore.git
COMMIT=5dcd67fc9cec7cc8d71fd520f40c898de4a4c53d
HERE=$(cd "$(dirname "$0")/.." && pwd)
SRC=${PONG_AUTHSTORE_SOURCES:-$HOME/hakios/refs/AppleAuthStore}
PAGESIZE=${AUTHSTORE_PAGESIZE:-16384}
STOREFRONT=${AUTHSTORE_STOREFRONT:-143441-1,29}

if [ "${1:-}" = "--fetch" ]; then
  if [ ! -d "$SRC/.git" ]; then
    mkdir -p "$(dirname "$SRC")"
    git clone --depth 1 "$REPO" "$SRC"
  fi
  git -C "$SRC" fetch --depth 1 origin "$COMMIT" 2>/dev/null || true
  git -C "$SRC" checkout -q "$COMMIT"
  echo "AppleAuthStore ready at $SRC ($(git -C "$SRC" rev-parse --short HEAD))"
  exit 0
fi

OUT=$(realpath -m "${1:-$HOME/hakios/build/authstore}")
W=$OUT/work
if [ ! -d "$SRC/compat" ]; then
  echo "AppleAuthStore sources missing at $SRC (run: scripts/build-pong-authstore.sh --fetch)" >&2
  exit 1
fi

TOOLCHAIN=${UNIXNU_TOOLCHAIN:-}
if [ -z "$TOOLCHAIN" ]; then
  for cand in "$HOME/hakios/toolchain" "/opt/unixnu-linux"; do
    if [ -d "$cand/llvm/bin" ]; then TOOLCHAIN="$cand"; break; fi
  done
fi
[ -n "$TOOLCHAIN" ] && [ -x "$TOOLCHAIN/llvm/bin/clang" ] || {
  echo "Missing Linux clang toolchain (set UNIXNU_TOOLCHAIN)" >&2; exit 1;
}
CLANG_BIN="$TOOLCHAIN/llvm/bin"

LD_BIN=${PONG_LINKER:-}
if [ -z "$LD_BIN" ]; then
  for cand in "$TOOLCHAIN/linker/prefix/bin" "$TOOLCHAIN/bin"; do
    if [ -x "$cand/ld" ]; then LD_BIN="$cand"; break; fi
  done
fi
[ -n "$LD_BIN" ] && [ -x "$LD_BIN/ld" ] || {
  echo "Missing Mach-O ld64/cctools dir (set PONG_LINKER)" >&2; exit 1;
}

IOS_SDK=${IOS_SDK:-}
[ -n "$IOS_SDK" ] && [ -d "$IOS_SDK/usr/include" ] || {
  echo "Missing iOS SDK (set IOS_SDK to e.g. iPhoneOS16.5.sdk)" >&2; exit 1;
}

CODESIGN=${DITING_CODESIGN:-$(command -v codesign || true)}
[ -n "$CODESIGN" ] && [ -x "$CODESIGN" ] || {
  echo "Missing codesign-compatible tool (set DITING_CODESIGN)" >&2; exit 1;
}

rm -rf "$OUT/auth-lib" "$OUT/auth-bin" "$OUT/plists" "$W/bin" "$W/inc" "$W/compat" "$W/compat-src" \
       "$W/unixnu-anisetted" "$W/unixnu-nacd" "$W/unixnu-sapd"
mkdir -p "$OUT/auth-lib" "$OUT/auth-bin" "$OUT/plists" "$W/bin" "$W/inc/xpc" "$W/sdk"

# Build Mach-O linker stubs using Nothoing-phone-2's tools/sdk-stubs.py.
if [ ! -e "$W/sdk/.authstore-stubs" ]; then
  python3 "$HERE/tools/sdk-stubs.py" "$IOS_SDK" "$W/sdk" \
    --clang "$CLANG_BIN/clang" --ld "$LD_BIN/ld" \
    CoreFoundation Foundation Security IOKit libSystem libobjc libc++ libz
  touch "$W/sdk/.authstore-stubs"
fi

# Stub libMobileGestalt.dylib for cctools-port ld (which ignores .tbd files).
if [ ! -e "$W/sdk/usr/lib/libMobileGestalt.dylib" ]; then
  cat > "$W/mg_stub.c" <<'E'
void MGCopyAnswer(void) {}
void MGGetBoolAnswer(void) {}
void MGGetSInt32Answer(void) {}
void MGGetSInt64Answer(void) {}
E
  "$CLANG_BIN/clang" -target arm64e-apple-ios27.0 -dynamiclib \
    -install_name /usr/lib/libMobileGestalt.dylib \
    --start-no-unused-arguments --ld-path="$LD_BIN/ld" --end-no-unused-arguments \
    "$W/mg_stub.c" -o "$W/sdk/usr/lib/libMobileGestalt.dylib"
fi

# C++-safe xpc.h shim for Linux cross-compilation.
cat > "$W/inc/xpc/xpc.h" <<'E'
#ifndef PONG_AUTHSTORE_XPC_H
#define PONG_AUTHSTORE_XPC_H
#ifdef __cplusplus
extern "C" {
#endif
#include_next <xpc/xpc.h>
#ifndef XPC_RETURNS_RETAINED
#define XPC_RETURNS_RETAINED
#endif
typedef xpc_object_t xpc_endpoint_t;
xpc_connection_t xpc_connection_create(const char *name, dispatch_queue_t targetq);
xpc_endpoint_t xpc_endpoint_create(xpc_connection_t connection);
xpc_connection_t xpc_connection_create_from_endpoint(xpc_endpoint_t endpoint);
xpc_connection_t xpc_connection_create_mach_service(const char *name, dispatch_queue_t targetq, uint64_t flags);
const char *xpc_connection_get_name(xpc_connection_t connection);
void xpc_connection_activate(xpc_connection_t connection);
#ifdef __cplusplus
}
#endif
#endif
E

for tool in strip otool nm lipo ar ranlib codesign_allocate install_name_tool; do
  if [ -x "$LD_BIN/$tool" ]; then
    ln -sf "$LD_BIN/$tool" "$W/bin/$tool"
  fi
done
ln -sf "$CODESIGN" "$W/bin/codesign"

cat > "$W/bin/ld" <<E
#!/bin/sh
args=""
for a in "\$@"; do
  case "\$a" in
    *libMobileGestalt.tbd) args="\$args -lMobileGestalt" ;;
    *.tbd|-lpthread) ;;
    *) args="\$args \$a" ;;
  esac
done
# shellcheck disable=SC2086
exec "$LD_BIN/ld" -L"$W/sdk/usr/lib" -F"$W/sdk/System/Library/Frameworks" \$args -framework CoreFoundation
E
chmod +x "$W/bin/ld"

for cc in clang clang++; do
  cat > "$W/bin/$cc" <<E
#!/bin/sh
tgt="-target arm64e-apple-ios27.0"
for a in "\$@"; do
  case "\$a" in -target|-arch) tgt=""; break ;; esac
done
exec "$CLANG_BIN/$cc" \$tgt --start-no-unused-arguments --ld-path="$W/bin/ld" -isystem "$W/inc" -isystem "$IOS_SDK/usr/include" --end-no-unused-arguments "\$@"
E
  chmod +x "$W/bin/$cc"
done

cat > "$W/bin/libtool" <<E
#!/bin/sh
out=""
tmp=\$(mktemp -d)
trap 'rm -rf "\$tmp"' EXIT
objs=""
i=0
while [ \$# -gt 0 ]; do
  case "\$1" in
    -static|-c|-no_warning_for_no_symbols) shift ;;
    -o) out="\$2"; shift 2 ;;
    *.a)
      i=\$((i + 1))
      d="\$tmp/a\$i"
      mkdir -p "\$d"
      (cd "\$d" && "$LD_BIN/ar" x "\$(realpath "\$1")")
      for f in "\$d"/*.o; do
        [ -e "\$f" ] && objs="\$objs \$f"
      done
      shift ;;
    *) objs="\$objs \$1"; shift ;;
  esac
done
rm -f "\$out"
# shellcheck disable=SC2086
"$LD_BIN/ar" rcs "\$out" \$objs
E
chmod +x "$W/bin/libtool"

cat > "$W/bin/xcrun" <<E
#!/bin/sh
if [ "\$1" = "--sdk" ] && [ "\$2" = "iphoneos" ] && [ "\$3" = "--show-sdk-path" ]; then
  echo "$IOS_SDK"
  exit 0
fi
if [ "\$1" = "--sdk" ] && [ "\$2" = "iphoneos" ] && [ "\$3" = "--find" ]; then
  shift 3
  command -v "\$1"
  exit \$?
fi
exec "\$@"
E
chmod +x "$W/bin/xcrun"
export PATH="$W/bin:$PATH"

cdhash_of() {
  "$CODESIGN" --display --verbose=4 "$1" 2>&1 | sed -n 's/^CDHash=//p'
}

mkdir -p "$W/compat-src/scripts"
cp -r "$SRC/compat" "$W/compat-src/compat"
ln -s "$SRC/anisetted" "$W/compat-src/anisetted"
cp "$SRC/scripts/build-compat.py" "$W/compat-src/scripts/build-compat.py"
python3 - "$SRC/compat/AppleAuthStoreCompat.mm" "$W/compat-src/compat/AppleAuthStoreCompat.mm" "$STOREFRONT" <<'PY'
import sys
src, dst, sf = sys.argv[1:4]
text = open(src, 'r', encoding='utf-8').read()
old = '#define DEFAULT_STOREFRONT "143465-19,29"'
assert text.count(old) == 1, 'DEFAULT_STOREFRONT anchor mismatch'
open(dst, 'w', encoding='utf-8').write(text.replace(old, f'#define DEFAULT_STOREFRONT "{sf}"', 1))
PY

python3 "$W/compat-src/scripts/build-compat.py" --output "$W/compat" --pagesize "$PAGESIZE"
cp "$W/compat/lib/libunixnu_apple_auth_store.dylib" "$OUT/auth-lib/libunixnu_apple_auth_store.dylib"

python3 "$SRC/scripts/build-anisetted.py" --output "$W/unixnu-anisetted" --pagesize "$PAGESIZE" --sign
cp "$W/unixnu-anisetted" "$OUT/auth-bin/unixnu-anisetted"

python3 "$SRC/nacd/scripts/build-nacd.py" --output "$W/unixnu-nacd" --pagesize "$PAGESIZE" --sign
cp "$W/unixnu-nacd" "$OUT/auth-bin/unixnu-nacd"

python3 "$SRC/sapd/scripts/build-sapd.py" --output "$W/unixnu-sapd" --pagesize "$PAGESIZE" --sign
cp "$W/unixnu-sapd" "$OUT/auth-bin/unixnu-sapd"

python3 "$SRC/sapd/scripts/fetch-fp-engines.py" --output "$OUT/auth-bin/unixnu-fp-engines"
python3 "$SRC/sapd/scripts/fetch-aoskit.py" --output "$OUT/auth-bin/unixnu-fp-engines"

cp "$HERE"/package/authstore/org.unixnu.*.plist "$OUT/plists/"
chmod 755 "$OUT/auth-lib/libunixnu_apple_auth_store.dylib" \
          "$OUT/auth-bin/unixnu-anisetted" \
          "$OUT/auth-bin/unixnu-nacd" \
          "$OUT/auth-bin/unixnu-sapd"

HASHES="$(cdhash_of "$OUT/auth-lib/libunixnu_apple_auth_store.dylib") $(cdhash_of "$OUT/auth-bin/unixnu-anisetted") $(cdhash_of "$OUT/auth-bin/unixnu-nacd") $(cdhash_of "$OUT/auth-bin/unixnu-sapd")"
echo "$HASHES" > "$OUT/hashes"
echo "authstore: built ok (pagesize=$PAGESIZE), CDHashes: $HASHES"
