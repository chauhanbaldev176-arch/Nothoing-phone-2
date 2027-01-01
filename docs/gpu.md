# GPU on pong (Adreno 730v3, chip id 0x07030002)

State on 2026-12-22. Nothing here has run on the phone. FDT lines refer to the captured `work/phone-facts/fdt.dts`.

## First boots: GPU off

`board.toml` now has `diting_adreno_start=0 gpu-metal=0 diting_metal=0 sheng-fb-gpu=0 gpu-addon=0`. Leave out `--gpu-addon`.

| Boot argument | Effect at 1 | At 0 |
| --- | --- | --- |
| `diting_adreno_start` | starts GMU, SMMU context, ZAP and CP | returns before any GPU register access |
| `gpu-metal` or `diting_metal` | publishes the `IOAcceleratorES` service that Metal discovery finds | no Metal device. Both must be 0 |
| `sheng-fb-gpu` | offers frames to a GPU copy client; without a client the CPU copies | CPU copy only |
| `gpu-addon` | writes and mounts the plugin from the payload | no mount |

The CPU display path needs these, which stay set: `offline-mobile-graphics-load`, `offline-legacy-register`, `-gop`, `-pm`,
`-validate`, `-transfer`, `-cpu-present` (all 1) and `offline-legacy-phase=4`. `NativeLegacyDisplay::kickOnce` copies each BGRA surface
to the firmware framebuffer. RGBA16F surfaces are converted on the CPU (`sheng-fb-half=2`). Expected log lines:

1. `DITING_FB: published GOP display 1080x2412 ...`
2. `DITING_FB: first scanout; releasing boot console`
3. `DITING_FB: swap accepted #1 ...`, then `DITING_FB: transfer #1 rc=0x0 bytes=...`

Limits:

- CPU copying is only half of it: CoreAnimation must also draw in software. Upstream device records show that on iPadOS 17 and 18 and
  iOS 26. No record was found for iOS 27. Accepted swaps with black frames would point here.
- The Metal plugin also installs the 24B156 edge-touch and backlight-mode hooks in backboardd. They are absent with the GPU off, so test
  the home gesture and brightness again later.

### Blocker for any display, GPU or not

`build-pong-ios27-drivers.py` needs the GopFramebuffer and AppleKeyStoreState sources. The prepared pong tree has neither, and the core's
GopFramebuffer pin (b0d812d) does not match the script: 15 of 17 display edits and 7 of 8 presenter edits fail. All 25 match
`33e941a878dcf01b98dbd9160d798bd56e7551ea`. Clone both and set `PONG_EXTERNAL_DRIVERS` to their parent directory:

    git clone https://github.com/UniXNU/GopFramebuffer      && git -C GopFramebuffer checkout 33e941a878dcf01b98dbd9160d798bd56e7551ea
    git clone https://github.com/UniXNU/AppleKeyStoreState  && git -C AppleKeyStoreState checkout 6ff4f11d8fdf853351f8d98e1bbe1373fb8da2e6

The AppleKeyStoreState commit is the core's pin. It has not been compiled with this board.

## Kernel driver against pong

`scripts/check-pong-gpu.py` compares the driver with the FDT and the live phone dump and runs the driver's firmware planners on the host:

    python3 scripts/check-pong-gpu.py --fdt .../fdt.dts --firmware .../firmware/vendor/firmware --runtime .../runtime2.txt

| Fact | Pong | FDT line | Driver |
| --- | --- | --- | --- |
| GPU, RSCC, CX misc registers | 0x3d00000, 0x3d50000, 0x3d9e000 | 1475 | same |
| GMU, PDC, always-on | 0x3d68000, 0xb290000, 0x3d40000 | 21874 | same |
| GPU SMMU | 0x3da0000/0x40000, ACTLR 0x32b | 15419, 15433 | same |
| GPUCC, CX GDSC, GX GDSC | 0x3d90000, 0x3d99108, 0x3d9905c | 918, 1174, 1211 (read by hand) | same |
| Interrupts GPU, HFI, GMU | 332, 336, 337 (also live) | 1477, 21876 | same |
| Streams | GPU 0/1/2, GMU 5, mask 0x400 | 21852, 21859, 21866, 21883 | same |
| ZAP memory | 0x8b91a000/0x2000 | 157 | same |
| DDR votes | 12 entries | 1491 | same |
| Highest bank bit | 16 (LPDDR5), UBWC 4, swizzle 6 | 27949-27951 | same |
| Frequencies | 13, 900 to 220 MHz (also live) | 1550-1682 | same |
| DDR and LLCC tiers | all present | 13893, 13898 | same |

No diting value had to change. Two differences were left alone on purpose:

- **Voltage corners.** Pong's live `qcom,level` is lower than the driver's at levels 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11 and equal at 7, 12 (table below).
  The stock pong DT, diting and mayfly all use the driver's values, so the live ones look like an
  undervolt from the installed ROM. The driver runs without ACD and therefore keeps the higher corners. If the phone's command database
  lacks corner 0x1a0, the power table is refused and the log shows a failure, not a wrong vote.
- **SMMU limits.** Pong's live DT has no context-bank or stream-slot override (diting: 21 and 24). The driver keeps those as upper limits.

| Level | MHz | Pong live | Driver | FDT line |
| --- | --- | --- | --- | --- |
| 0 | 900 | 0x180 | 0x1a0 | 1551 |
| 1 | 862 | 0x140 | 0x180 | 1562 |
| 2 | 815 | 0x100 | 0x140 | 1573 |
| 3 | 765 | 0xe0 | 0x100 | 1584 |
| 4 | 710 | 0xc0 | 0xe0 | 1595 |
| 5 | 645 | 0x90 | 0xc0 | 1606 |
| 6 | 580 | 0x80 | 0x90 | 1617 |
| 7 | 515 | 0x80 | 0x80 | 1628 |
| 8 | 439 | 0x50 | 0x60 | 1639 |
| 9 | 364 | 0x40 | 0x50 | 1650 |
| 10 | 324 | 0x38 | 0x40 | 1661 |
| 11 | 285 | 0x30 | 0x38 | 1672 |
| 12 | 220 | 0x30 | 0x30 | 1683 |

## Firmware

The pong files match the driver, checked with its own code: `gmu_gen70000.bin` (57272 bytes) parses into 15 blocks inside the three GMU
regions; `a730_sqe.fw` (75924) fits its 77824-byte buffer; `a730_zap.mdt` selects b01 as code (2236 bytes) and b02 as signature (3896), with
a 4 KiB image at relocation base 0x1000. This shows structure only. TrustZone accepting the ZAP can only be seen on the phone.

## iOS 27 user stack

Metal discovery -> `NativeAdrenoMetal.bundle` -> metal2vulkan -> Turnip -> `NativeAdreno` user client.

Why it could not be rebuilt: the build scripts knew only arm64 iOS 16.6.1 and iPadOS 18. Nothing covered arm64e, the bundle name that the 24B156
kernel publishes, the pointer-authentication step for Rust, or packing. No source is missing:

| Input | Pin |
| --- | --- |
| UniXNU core (helper scripts) | 519d80242a5028ee123447b01bc3b809baed565f |
| Mesa, plus `patches/mesa/parity167,207,210,211` | 85fda3b36405bcaea8bffc64aa4f2651dc90770d |
| metal2vulkan, plus `patches/metal2vulkan/parity114` | 624bab3918de5b978e1101517abca2b4fa426565 |
| Frontend, Rust bridge, plugin | `drivers/DitingMetal` |
| Rust 1.98.0 with rust-src | rustup |

The three build scripts now accept `--guest-build 24B156`. `RustPacBoundary.c` gained upstream's `__cxa_atexit` wrapper (AdrenoMetal c9ebd2f).

Needed but not public source:

- **iPhoneOS 27 SDK** (Xcode; not in the IPSW, not redistributable).
- **An arm64e linker that reads `.tbd` files.** On this PC, ld64.lld 21.1.8 fails on the signed-pointer relocation. The toolchain's
  ld64-956.6 works once `tools/sdk-stubs.py` has turned the `.tbd` files into stubs; see `docs/gpu-route.md`.
- **A real `codesign`.** The core's Linux `codesign` does nothing.

### Recipe (Mac with Xcode 27)

    W=/path/outside/the/repo
    python3 scripts/prepare-pong-mesa.py --repository mesa --out $W/mesa
    python3 scripts/prepare-pong-metal-parity.py --repository metal2vulkan --out $W/m2v
    python3 scripts/build-pong-turnip.py --guest-build 24B156 --mesa $W/mesa --abi-directory drivers/DitingAdreno/submit \
        --tools-directory VENV/bin --venv VENV --output-dir $W/turnip --jobs 6
    python3 scripts/build-pong-metal-bridge.py --guest-build 24B156 --translator $W/m2v --core UNIXNU \
        --vulkan-include $W/mesa/include --output-dir $W/bridge
    python3 scripts/build-pong-metal-plugin.py --guest-build 24B156 --bridge-directory $W/bridge --core UNIXNU \
        --turnip-library $W/turnip/src/freedreno/vulkan/libvulkan_freedreno.dylib --output-dir $W/plugin
    ADRENO_PLUGIN_DIR=$W/plugin python3 UNIXNU/scripts/make-gpu-addon.py --publish --no-daemon $W/gpuaddon.bin

Also needed: meson, ninja, bison 3.7+, flex, glslangValidator, llvm-as, llvm-objcopy.

Resources: the metal2vulkan checkout is 1.7 GB, and its prepare script holds that in memory. Estimates, not measured: Turnip 1-2 GB per job; the
Rust bridge (fat LTO, one codegen unit) 8 GB or more. Plan for 16 GB. Do not build on the 3.8 GB PC, and keep trees out of a RAM-backed `/tmp`.

### Open: one wrapper script and the trust cache

There is no single wrapper script yet, and the trust-cache step is not written. The kernel must trust the three signed binaries of the bundle
before iOS loads them, which means adding their code hashes to the boot image's trust cache. This needs the user's decision.

## What waits for the IPSW

- The base trust cache that the hashes would join.
- The optional shader warm-up list (`--prime-list`).
- Any test of the plugin against the real 24B156 Metal and QuartzCore.

The add-on also needs a writable Data volume at boot, which nothing builds yet.

## Bring-up order on the phone

Change one step per boot, with `--kernel-arg`. Each needs the user's approval. Lines read `DITING ADRENO: <text> result=<n> a=... b=...`.

1. **GPU off.** The display lines above, and no `DITING ADRENO` line.
2. **Identify, reads only:** `diting_adreno_start=2`. Expect `identify ...` lines (clocks, command database, voltage corners), then
   `STAGE 2 done; nothing written`. Corners print as 16-bit values, lowest index in the lowest bits.
3. **GMU only:** `diting_adreno_start=3 diting_gpu_dcvs=0`. Runs step 4 up to `GMU power handshake`, then
   `STAGE 3 done; GMU awake, CP not started` with the GMU core and HFI firmware versions. No ZAP call. Power off fully before step 4.
4. **GPU core only:** `diting_adreno_start=1 diting_gpu_dcvs=0`. Expect in order: `startup requested; no accelerator published`,
   `parent ARC votes acknowledged`, `CX clocks`, `GPU SMMU actual IDs`, `GMU native4K context`, `GPU native4K/SQE prepared`,
   `GMU firmware/HFI`, `GMU power handshake`, `CP ME_INIT drained`, `GPU IRQ332 owner`, `CP ready; authenticated nonsecure fence`,
   `CP/user-client startup`; all with result 0. The level is 324 MHz.
5. **Frequency scaling:** first check that `GPU temperature 0.1 C and raw` has result 0 and that `GPU_TEMP` in the console's `gpu` reply
   moves between two reads. Then replace `diting_gpu_dcvs=0` with `diting_gpu_top=7` (515 MHz at most) and expect `DCVS worker started`.
   Only after that leave out `diting_gpu_top`, which allows 900 MHz. See "Speed and heat".
6. **Metal:** add `gpu-metal=1 gpu-addon=1` and `--gpu-addon`. Expect `DITING_INIT: gpu-addon files=... fail=0`,
   `DITING METAL: ... publication status=0x0`, `Diting Metal: real device returned to matching stock discovery status=0x0`.
7. **GPU frame copy:** add `sheng-fb-gpu=1`. Expect `DITING_FB: GPU handoff presenter ready`, then `gpu scanout complete #1 status=0x0`.

Stop and return to step 1 on any `SKIP`, `FAIL`, `SMMU FAULT` or `CP/SMMU fault; retain BOs`. `SKIP GX already powered; require cold boot` means a
full power-off is needed. `SKIP ZAP reservation overlaps boot payload` means the RAM window is wrong.

## Speed and heat

State 2026-12-25: host tests `tests/test_pong_gpu_dcvs.py` and `tests/test_pong_flip.py`; neither scaling nor flipping has run on the phone.

- **Temperature:** the hotter of `gpuss-0` and `gpuss-1` (TSENS0 sensors 14 and 15, FDT 9241 and 9281). From 95 C (pong's own GPU trip) the
  fastest allowed level drops one step per 50 ms, from 105 C straight to 220 MHz; below 90 C it recovers one step at a time. Without a
  fresh reading of both sensors the clock never rises and is held to 324 MHz or less. Skin temperature is not limited.
- **Load:** the slowest level that keeps the GPU 60 % busy or less, 515 MHz at least while touched (645 MHz when the panel runs faster than 60 Hz), also while the picture
  still moves up to 3 s after the touch. When a frame of that movement comes late above 60 Hz, 900 MHz until the picture stands still. Going down waits 200 ms.
  The first touch, or the first GPU work after a pause, raises the clock at once instead of at the next 50 ms look, never past the
  temperature limit of the last look.
- **CPU clock:** the fast cores hold 90 % of their cap (60 % at 60 Hz) from a touch until the picture stands still, and the full cap from the
  first late frame on. From 95 C the temperature limit wins. In run gov-1 Core Animation started each frame about 3.5 ms after it had
  finished encoding the last one, 6 ms before the GPU was done: the wait is for its one encoding thread, not for the GPU.
- **`pong_prime=1`** (default off; console `prime on`, `prime off` changes it live): the thread that draws iOS's frames stays on the X2 (CPU7); XNU takes the X2 and the A710s for alike.
  Without it, the log line `Diting CPU: frame thread priority=... frames per core ...` (at 256, 512, ... frames) only says where the thread
  ran. A real-time thread (priority 97 or more) is never bound.
- **8-bit frames** (default; `[screen]` in the profile; `pong_fb8=0` for half float). The older **`pong_fb8=1`** did it for all of QuartzCore and gave wrong colours: iOS draws its frame as 8-bit BGRA instead of half float, half the memory
  traffic for the main pass and the copy. QuartzCore picks half float because `vmm-present` in our device tree makes it take the phone for a
  virtual machine; the option answers no to QuartzCore in backboardd alone. About 40 other places there read the same answer and then
  behave as on a real iPhone. `DITING_FB: gpu scanout offer ... fmt=1 stride=4320` proves it (`fmt=3 stride=8640` is half float).
- **Failed GMU vote:** no further votes, because the message queue is then unusable. The clock stays where it is; at 95 C, or without a
  reading above 324 MHz, the driver refuses new GPU work until a restart. The screen then freezes.
- **`pong_hz=120`** (also 90 and 60; without it nothing is written to the panel). Two SM8475 relatives found that the boot loader leaves the
  display engine sending one picture per 60 panel refreshes, so about one a second reaches the glass while screenshots look fine. Not yet
  measured on pong. Before iOS opens the display, the driver (1) sets one picture per refresh, (2) checks that the panel answers as an awake
  NT37705 (register 0a = 9c, 2f = 00, 01 or 30), (3) sends the vendor's own mode bytes from the device tree if the mode differs, (4) counts
  the pictures sent for one second. Only a result within 5 % of the target counts, and iOS is told the measured
  rate (115 on this panel), not the nominal one. The boot waits for it before launchd (at most 3 s, log `boot waited`), because the render
  server reads the rate once, when it opens the display. Otherwise the vendor's bytes for the old
  mode go back and iOS stays at 60. Keep `vsync=60 vsync-fixed=1`: those are the start and fallback values.
- **Console `display`**, called twice some seconds apart: `RATE glass_fps` is what the display engine sent to the glass, `panel_hz` that times the
  autorefresh interval (rough when the interval is above 1), `iOS_hz` what iOS is told, `measured_hz` the proven rate (0: none), `mismatch` why
  the driver would refuse (0: ready; bits in `refreshMismatch`). `FRAMES` counts what iOS drew: `moving_fps` leaves out pauses over 100 ms,
  `missed_vsyncs` counts refreshes that passed without a new frame meanwhile. `display panel` shows the mode switch.
- **`diting_tu=N`** (boot option read by the Metal plugin): 1 or absent = Turnip chooses tile memory (GMEM) or system memory for each pass by
  estimated bandwidth; 0 = all in system memory (run tu0-1: 10.4 ms of GPU time a frame against 8.2 ms); 2 = all in GMEM; 3 = Turnip
  chooses by measured GPU time; 4 = as 1, but passes that draw to an uncompressed IOSurface go to system memory (needs the Turnip patch
  `patches/mesa/pong/0001`); 5 = as 1, but passes over at most 640x256 pixels go to system memory (patch `0002`; the blur steps of the glass,
  which in run sm-6 all went through GMEM, a 12x6 one too). In run hz-2 the choice put
  9 of 10 passes in GMEM (trace event 84: GMEM passes, their kpixels, then the same for system memory).
- **`pong_gpu_widgets=1`** (default off): `chronod` and `com.apple.MapKit...` may open the GPU.
- **`diting_m2v=BITS`** (default 13, read by the Metal plugin; without 2, whose reads out of bounds stopped the GPU in runs calls-15 and calls-19): 1 = render calls are checked at once and translated on a second thread (it
  still waits for the previous pass when the next one opens); 2 = backboardd's shaders run without buffer bounds checks (only its own; other
  processes keep them; all its pipelines are compiled again at the first start); 4 = render targets the CPU may also read stay
  compressed, their CPU copies go through a staging buffer. All three from UniXNU-elden, where they are always on. 8 = with 1, a pass of
  under 32 calls is translated at its end by the caller, since the next pass would only wait for the second thread to wake up.
- **Screenshots over the console show greys as olive:** a pixel is sent as 3 bits red, 3 green, 2 blue, cut off, so a grey of 32 to 63 becomes
  (36, 36, 0). Judge a colour cast on the panel itself.
- With `diting_gpu_trace=3` event 81 ends with the queue priorities (front | back<<8), event 11 with the GPU's MHz at the frame's end, and
  event 85 says where the encoding time went (fields in `scripts/decode-gpu-trace.py`). Encode time (81) less "all bridge calls" (85) is Core
  Animation's own. Under `diting_m2v=1` the four draw parts run on the other thread, so they are no longer part of the draws' time.
- **`pong_flip=1`** (default off, needs `pong_hz` and `sheng-fb-gpu=1`): the GPU draws each frame in the hidden one of two buffers and the
  display engine then changes to it, so no half-drawn frame is seen. The second buffer is 0xa00000 bytes after the first, inside the boot
  loader's splash region (0xb8000000, 0x2b00000 bytes, reserved in the vendor's device tree). Only the pipe's source address and its flush
  bit are written. It starts after `pong_hz` has proven the panel's rate. If a change is not taken within 50 ms, the picture goes back to the
  first buffer and every later frame is copied there as without the option. The Metal plugin must be built from this tree
  (`GPU_REPO=$HOME/hakios/pong-ios27 gpu-user.sh plugin`, then `sign`); an older one is noticed at its first frame and copying
  goes on. Console `display`, line `FLIP`: `phase` 0 not started, 1 flipping, 2 given up; `error` is `FlipError` in `DitingDisplayFlip.h`;
  `latch_us`, `avg_us` and `worst_us` say how long the display took to change. While flipping, kernel text (a panic too) goes to the first
  buffer, which may be the hidden one: leave the option out when hunting a panic by its text on the screen.
- **No 60 Hz limit for apps in our build** (read from 24B156's QuartzCore, not yet seen on the phone): Core Animation holds apps without
  `CADisableMinimumFrameDurationOnPhone` to 60 only where MobileGestalt's `SupportsPerseus` is true. That comes from `supports-apt` in
  `/arm-io/disp0` of the Apple device tree, else `APTDevice` of an `AppleCLCD` service. We publish neither, so do not add them. If they are
  ever needed, `CA_ENABLE_HIGH_FRAME_RATE_RESTRICTION=2` in an app's environment lifts the limit; as a `com.apple.coreanimation` preference it
  is read only on systems with Apple's internal interface.
- **`vsync=120`** alone only speeds up the timer that iOS draws by.
- **Shader cache:** kept in `Library/Caches/org.unixnu.metal` of the process's user on the Data volume, or in the process's own caches if
  the sandbox refuses. Turnip's part is keyed by the library's build UUID, so it survives restarts and starts empty after a rebuild.
  `METAL2VULKAN_SHADER_CACHE_OPTIONAL` is set only when no directory is writable; that process then compiles again at each launch.
  In run gpu-2 backboardd reported `V cache hit0 miss8 wr6`; `hit` above 0 at the next start proves persistence. Our add-on has no
  `--prime-list`, so nothing is compiled ahead.

## Wanted from the phone

- Raw command database (0x80860000, 0x20000 bytes, or `/sys/kernel/debug/cmd-db`): shows whether corner 0x1a0 exists.
- `dmesg` lines with kgsl, gmu and arm-smmu right after an Android boot: GMU firmware version and SMMU bank and slot counts.
- The stock Nothing OS `vendor_boot`, if available, to confirm the voltage-corner explanation.

## Evidence

- **Tested on this PC:** all driver values in the table except the GPUCC row; firmware structure; the 25 GopFramebuffer edits; all Mesa and
  all 23 metal2vulkan patches apply to the pinned files; ld64.lld fails as described; ld64-956.6 links with stubs.
- **Only syntax-checked:** the changed Python scripts.
- **Not tested:** any GPU start, the 24B156 user-stack build, `RustPacBoundary.c`, software drawing on iOS 27, everything on the phone.
