#!/bin/bash
# usage: build.sh OUT : the unsigned app installer parts for 24B156 from UniXNU's scripts/appsync (GPL-3.0-or-later, not copied here):
#   OUT/as (adapter for installd and its helper), OUT/asl (ldid, which re-signs an app on the phone), OUT/pong-appinst (installs an .ipa)
# ldid, OpenSSL and libplist are fetched at the versions and checksums that UniXNU pins. The compiler and SDK stubs are the GPU libraries'.
set -euo pipefail
W=${GPU_USER:-$HOME/hakios/build/gpu-user}; R=${APPSYNC_SRC:-$HOME/hakios/refs/UniXNU/scripts/appsync}
C=${APPSYNC_CACHE:-$HOME/hakios/build/appsync}; J=${JOBS:-2}; A=/System/Cryptexes/App; D=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1" "$C"; O=$(realpath "$1"); cd "$C"
python3 -I - "$R/signer-sources.json" <<'PY'
import hashlib, json, pathlib, sys, tarfile, urllib.request
for name, s in json.load(open(sys.argv[1])).items():
    if pathlib.Path(name).is_dir(): continue
    data = urllib.request.urlopen(s['url'], timeout=120).read()
    if hashlib.sha256(data).hexdigest() != s['sha256']: sys.exit(name + ': checksum differs')
    pathlib.Path(name + '.tgz').write_bytes(data)
    with tarfile.open(name + '.tgz') as t: t.extractall('unpack', filter='data')
    pathlib.Path('unpack', s['directory']).rename(name)
PY
S="-isysroot $W/sdk -O2"
if [ ! -s openssl/libcrypto.a ]; then
    cat > pong.conf <<'PERL'
my %targets = ("pong-ios" => { inherit_from => ["ios-common"], cflags => add("-fno-common"), lib_cppflags => add("-DL_ENDIAN"),
    bn_ops => "SIXTY_FOUR_BIT_LONG RC4_CHAR" });
PERL
    (cd openssl && CC="$W/bin/clang" CFLAGS="$S" AR=llvm-ar RANLIB=llvm-ranlib perl Configure --config="$C/pong.conf" pong-ios \
        no-shared no-tests no-apps no-asm no-module no-engine no-docs >/dev/null && { nice make -j"$J" build_generated && nice make -j"$J" libcrypto.a; } >build.log 2>&1) ||
        { tail -20 openssl/build.log; exit 1; }
fi
mkdir -p obj
{ for n in STRDUP STRNDUP STRERROR GMTIME_R LOCALTIME_R TIMEGM STRPTIME MEMMEM TM_TM_GMTOFF TM_TM_ZONE; do echo "#define HAVE_$n 1"; done
  echo '#define __LITTLE_ENDIAN__ 1'; echo '#define PACKAGE_VERSION "2.7.0"'; } > obj/config.h
for f in libplist/src/*.c libplist/libcnary/node*.c; do
    "$W/bin/clang" $S -Wno-macro-redefined -DHAVE_CONFIG_H -DLIBPLIST_STATIC -Iobj -Ilibplist/include -Ilibplist/src -Ilibplist/libcnary/include \
        -c "$f" -o "obj/p-$(basename "$f" .c).o"
done
[ -e ldid/.patched ] || { patch -d ldid -p1 < "$R/ldid-adhoc.patch" && touch ldid/.patched; }
[ -e ldid/.pong ] || { patch -d ldid -p1 < "$D/ldid-pong.patch" && touch ldid/.pong; }
"$W/bin/clang++" $S -std=c++17 -fvisibility=hidden '-DLDID_VERSION="af86971"' -Ildid -Iopenssl/include -Ilibplist/include -c "$R/ldid-library.cpp" -o obj/ldid.o
"$W/bin/clang++" $S -dynamiclib -Wl,-install_name,$A/asl -Wl,-exported_symbol,_unixnu_ldid_sign_bundle -Wl,-dead_strip -o "$O/asl" \
    obj/ldid.o obj/p-*.o openssl/libcrypto.a
M="$S -fobjc-arc -fblocks -Wall -Wextra"
"$W/bin/clang" $M -c "$R/AppSync.m" -o obj/appsync.o
"$W/bin/clang" $M -DAS_SIGNER_PATH="\"$A/asl\"" -c "$R/Signing.m" -o obj/signing.o
"$W/bin/clang" $S -dynamiclib -Wl,-install_name,$A/as -Wl,-reexport_framework,Foundation -Wl,-compatibility_version,300 -Wl,-current_version,5000 \
    -framework CoreFoundation -lobjc -o "$O/as" obj/appsync.o obj/signing.o
"$W/bin/clang" $M -framework Foundation -o "$O/pong-appinst" "$D/pong-appinst.m"
ls -l "$O"
