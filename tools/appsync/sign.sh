#!/bin/bash
# usage: sign.sh UNSIGNED OS OUT : signs ad hoc, approved by the user 2027-01-01: the adapter (as), ldid (asl), pong-appinst, and copies of
# Apple's installd and com.apple.MobileInstallationHelperService that load the adapter. Nothing else may be signed here.
# OS holds installd, helper, helper.Info.plist and launchd.plist (/System/Library/xpc) from the 24B156 image. OUT becomes the add-on folders; OUT/trust lists what must be trusted.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); R=${APPSYNC_SRC:-$HOME/hakios/refs/UniXNU/scripts/appsync}
S=${RCODESIGN:-$HOME/hakios/build/gpu-user/sign-dl/apple-codesign-0.29.0-x86_64-unknown-linux-musl/rcodesign}; O=$3; H=com.apple.MobileInstallationHelperService
rm -rf "$O"; mkdir -p "$O"/{app,libexec,helper,xpc,t}
"$S" sign --binary-identifier dev.pong.appsync "$1/as" "$O/app/as"
"$S" sign --binary-identifier dev.pong.ldid "$1/asl" "$O/app/asl"
"$S" sign --binary-identifier dev.pong.appinst --entitlements-xml-path "$D/pong-appinst.entitlements" "$1/pong-appinst" "$O/libexec/pong-appinst"
PYTHONDONTWRITEBYTECODE=1 python3 - "$R" "$2" "$O/t" <<'PY'
import hashlib, pathlib, sys
sys.path.insert(0, sys.argv[1])
from macho import add_dylib
# The two programs of iOS 27.2.1 (24B156); another version must be looked at first.
PIN = {'installd': '408906e8625f927a9165a13ec07398e4a21f7e1dd60d1ad385d17801bd0fdf06',
       'helper': 'd0a25d6cdc5d99471e18895ba050bff23f9f9f94bba7a2843693de5df00a808c'}
for n in PIN: pathlib.Path(sys.argv[3], n).write_bytes(add_dylib(pathlib.Path(sys.argv[2], n).read_bytes(), '/System/Cryptexes/App/as', PIN[n]))
PY
"$S" sign "$O/t/installd" "$O/libexec/installd"
"$S" sign "$O/t/helper" "$O/helper/$H"
cp "$2/helper.Info.plist" "$O/helper/Info.plist"; echo 24B156 > "$O/helper/pong"
python3 "$D/start-list.py" "$2/launchd.plist" "$D/com.pong.appinst.plist" "$O/xpc"
python3 "$D/same-rights.py" "$2/installd" "$O/libexec/installd"; python3 "$D/same-rights.py" "$2/helper" "$O/helper/$H"
chmod 755 "$O"/app/* "$O"/libexec/* "$O/helper/$H"; rm -rf "$O/t"
(cd "$O" && ls app/* libexec/* "helper/$H") > "$O/trust"; cat "$O/trust"
