# Route to Metal on pong (Adreno 730, iOS 27.2.1)

State 2026-12-25. Nothing here has run on the phone. Background and register checks: `docs/gpu.md`.

Chain: Metal finds `IOAcceleratorES` -> loads `NativeAdrenoMetal.bundle` -> metal2vulkan (Rust) -> Turnip -> our kernel driver.
The diting port reports 60 fps with this chain on the same chip and iOS build (their README; not checked by us).

## 1. What needs a Mac

Nothing was found that strictly needs one, but two pieces have not been built on Linux yet.

| Piece | On this PC | Evidence |
| --- | --- | --- |
| Kernel driver, GPU firmware | yes | already in `storage3.macho` |
| Metal front end, plugin (Objective-C++) | yes | both compile as arm64e in 4-11 s, under 250 MB |
| Linking arm64e | yes, with `tools/sdk-stubs.py` | a test link of the front end left only the 149 Rust functions open |
| Rust bridge | not tried | needs no Apple SDK, but arm64e `std` must be built; memory may exceed this PC |
| Turnip | not tried | the pinned Mesa source would not download (connection resets) |

The local compiler is `~/hakios/build/compiler/build/bin/clang`, the linker `~/hakios/build/compiler/toolchain/CommandLineTools/usr/bin/ld`.
The SDK is the iPhoneOS 16.5 one in `~/hakios/sdks`. It lacks one constant, so pass
`-DMTLLanguageVersion3_1='((MTLLanguageVersion)0x30001)'` for the front end. The three build scripts still call `xcrun`; a Linux run needs
a shim for it. SDK files stay on this PC.

    cp -as ~/hakios/sdks/iPhoneOS16.5.sdk $W/sdk
    python3 tools/sdk-stubs.py ~/hakios/sdks/iPhoneOS16.5.sdk $W/sdk --clang CLANG --ld LD libSystem libobjc libc++ libz libresolv \
        libiconv Foundation CoreFoundation Metal IOSurface IOKit QuartzCore CoreGraphics

### On a GitHub Mac instead

`tools/gpu-ci/gpu-user.yml` builds all three files unsigned on the `xcode-27` runner (it has Xcode 27.2). Never run.
`tools/gpu-ci/export.sh NEW_DIRECTORY` copies the 59 needed files (`files.txt`) and the workflow, and stops on private paths, MAC
addresses or binaries. It uploads nothing. The workflow is not in `.github/`, so this repository never starts it.
metal2vulkan is GPL-2.0-or-later or LGPL-3.0-or-later. Read the other licences before making any such repository public.

### Ready-built elsewhere

None found. UniXNU's AdrenoMetal, NativeMetal and Adreno740 are public source with empty release lists. Their macOS workflow uploads
logs only. diting's scripts stop at iPadOS 18, so its iOS 27 recipe is not public. NativeMetal names the Adreno 740/750 only.

## 2. Kernel start order

The kernel has the driver, the add-on writer and the accelerator service. Modes 2 and 3 need this branch in the kernel: `storage3.macho`
ignores them. One change per boot, each with the user's yes. Never pass `diting_gpu_lock_max=1` or `diting_memory_bw=0`.

| Step | Arguments | Pass when | Risk |
| --- | --- | --- | --- |
| A | `diting_adreno_start=2` | `STAGE 2 done; nothing written` | low, reads only |
| B | `diting_adreno_start=3 diting_gpu_dcvs=0` | `STAGE 3 done; GMU awake` | medium: hang or restart |
| off | full power-off | | the driver refuses a GPU that is already on |
| C | `diting_adreno_start=1 diting_gpu_dcvs=0` | `CP ready; authenticated nonsecure fence` | medium: TrustZone may refuse the firmware |
| D | C + `gpu-metal=1 gpu-addon=1` and `--gpu-addon FILE` | `gpu-addon files=... fail=0`, then `real device returned` | high: interface crash loop |
| E | D + `sheng-fb-gpu=1` | `gpu scanout complete #1 status=0x0` | medium |
| F | E with `diting_gpu_top=7` instead of `diting_gpu_dcvs=0` | `DCVS worker started`, no `vote failed` | medium: first clock changes; see "Speed and heat" in `docs/gpu.md` |

A to C need no user part. After any GPU fault the driver stays off until a restart. Way back: start without these arguments.

## 3. Getting it into iOS

No pinned OS file changes. `make-gpu-addon.py` packs the bundle (64 MiB limit) and `build-pong-ios27-bootimg.py --gpu-addon` puts it in the
boot image. The kernel writes it to `/private/var/ngpu` on the Data volume, then overlays `/private/var/ngpu/addons` read-only on
`/System/Library/Extensions`. Without `gpu-addon=1` there is no overlay, so removing the argument undoes it; the files stay in Data.

iOS also has to trust the three binaries: ad-hoc signatures, and their code hashes in the boot image's trust cache. That step was refused
earlier, is not built here, and waits for the user's decision. Steps D to F depend on it.

## 4. Stopgap: Metal drawn by the CPU

Arcturus (MIT, `refs/hackios-xnu-kernel-darwin/graphics/arcturus`) is a Metal plugin that can also draw on the CPU, Liquid Glass included.
Its authors report 10-20 fps on a POCO X5 Pro. On this PC all 39 plugin files and 18 core files compiled as arm64e and linked, without
its shader compiler (Mesa 25.0.7, download failed), so that file cannot draw yet. It also needs a small kernel change, because ours offers
the accelerator only after the GPU has started, and the same signing step. Its own build strips pointer signatures for older CPUs; pong
must keep them. It would fix missing buttons, not heat or speed.
