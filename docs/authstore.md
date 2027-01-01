# Apple ID, iCloud, APNs, and App Store (`UniXNU/AppleAuthStore`)

Integration of [`UniXNU/AppleAuthStore`](https://github.com/UniXNU/AppleAuthStore) (`5dcd67f`) for Nothing Phone (2) (`pong`, iOS 27.2.1 `24B156`, Linux cross-compile).

> **Account risk:** AppleAuthStore replaces checks that normally rely on Apple's Secure Enclave. Use a **spare Apple ID**, never your main account.

## What is wired in

### Kernel patches (`patches/xnu-ios27/series`)
- `pong-exec-strstr.patch` — provides `strstr()` via `strnstr()` in `bsd/kern/kern_exec.c`.
- `apple-auth-store-inject.patch` — upstream injection patch: colon-appends `/usr/lib/libunixnu_apple_auth_store.dylib` for allowlisted Apple ID, iCloud, APNs, Activation, and App Store platform binaries (boot args `ios-auth-compat=1`, `ios-store-compat=1`; set `0` to disable), and grants `__mac_syscall('AMFI', 90)` bits (`0xbfULL`) only for matching platform binaries.
- `pong-authstore-mount.patch` — mounts read-only overlays inside `diting_ios27_init_data_from_os()` (boot arg `pong-authstore=1` default; `0` disables):
  - `/private/var/ngpu/auth-lib` → `/usr/lib`
  - `/private/var/ngpu/auth-bin` → `/usr/libexec`
  - `/private/var/ngpu/auth-xpc` → `/System/Library/xpc` (skipped when `appsync=1` already mounts `/System/Library/xpc`)
- `pong-authstore-jetsam-floor.patch` — applied after `pong-gpu-memlimits.patch`; raises the Jetsam floor to 256 MB active (non-fatal) / 192 MB inactive for `unixnu-nacd`, `unixnu-anisetted`, and `unixnu-sapd` because iOS 27 ignores per-job `JetsamProperties` in `launchd.plist`.

### LaunchDaemons (`package/authstore/`)
- `org.unixnu.anisetted.plist` (`127.0.0.1:6969`, ADI/Store/MD/KBSYNC + `fpdec`)
- `org.unixnu.nacd.plist` (`127.0.0.1:19836`, pure `arm64` NAC + APNs identity minter)
- `org.unixnu.sapd.plist` (`127.0.0.1:8099`, Mescal/SAP engines from `/usr/libexec/unixnu-fp-engines`)

### Upstream prerequisite
Upstream `UniXNU` (`refs/UniXNU`) already ships `patches/xnu-12377/csops-entitlements-teamid.patch` and `vm-apple-protect-decrypt-err.patch`. If building against an older `UniXNU` commit that lacks `csops-entitlements-teamid.patch`, apply it from `AppleAuthStore/patches/xnu/csops-entitlements-teamid.patch`.

## Build on Linux (no Mac needed)

1. Rebuild the kernel with the new `patches/xnu-ios27/series` entries via your normal `scripts/build-pong-ios27.py` workflow.
2. Fetch and cross-compile the AuthStore runtime:
   ```sh
   scripts/build-pong-authstore.sh --fetch
   IOS_SDK=/path/to/iPhoneOS16.5.sdk \
   UNIXNU_TOOLCHAIN=/path/to/toolchain \
   PONG_LINKER=/path/to/linker/prefix/bin \
   DITING_CODESIGN=/path/to/codesign \
     scripts/build-pong-authstore.sh ~/hakios/build/authstore
   ```
3. Merge the 3 LaunchDaemon plists into Apple's `/System/Library/xpc/launchd.plist` (if using `appsync=1`, include `tools/appsync/com.pong.appinst.plist` in the **same** merge so all jobs live in one list):
   ```sh
   python3 scripts/authstore-launchd-list.py \
     /path/to/apple/System/Library/xpc/launchd.plist \
     ~/hakios/build/authstore/auth-xpc \
     package/authstore/org.unixnu.anisetted.plist \
     package/authstore/org.unixnu.nacd.plist \
     package/authstore/org.unixnu.sapd.plist
   ```
4. Add `auth-lib`, `auth-bin`, and `auth-xpc` to your GPU addon (`addon-add-dir.py` in `refs/UniXNU/scripts/addon-add-dir.py`), and pass all four signed binaries (plus any detached `launchd.plist.sig` if required by your trust setup) to `scripts/build-pong-ios27-bootimg.py --trust-binary ... --gpu-addon ...`.
   - Note: `auth-lib/libunixnu_apple_auth_store.dylib` and `auth-bin/unixnu-{anisetted,nacd,sapd}` must be in the trust cache.

## Boot arguments

All enabled by default once the kernel is rebuilt and the addon files are staged:
- `ios-auth-compat=1` (`0` disables Apple ID / iCloud / APNs injection)
- `ios-store-compat=1` (`0` disables App Store / AMS / StoreKit / installd injection)
- `pong-authstore=1` (`0` skips mounting `/private/var/ngpu/auth-{lib,bin,xpc}`)

If you use `appsync=1`, merge `org.unixnu.{anisetted,nacd,sapd}.plist` together with `com.pong.appinst.plist` into the single `/private/var/ngpu/appsync/xpc/launchd.plist`.
