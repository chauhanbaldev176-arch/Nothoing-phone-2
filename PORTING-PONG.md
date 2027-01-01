# pong (Nothing Phone (2)) from UniXNU-diting: changes and open items

> Early notes from before the first start, kept for the reasons behind the changes. For the current state see [README.md](README.md).

Target: iOS 27.2.1 (24B156, iPhone18,2) only. Delivery: RAM-only. The only phone command is `fastboot boot`. Nothing flashes `boot_b`, and nothing writes userdata or any other UFS area. The design is in `work/ram-boot-design.md`.

Nothing here has been booted on a pong. Every hardware claim comes from the live FDT and the read-only adb capture in `work/phone-facts`.

## What changed from diting

### Layout
- Kept: iOS 27 only, `patches/{xnu-ios27,components-ios27,toolchain,tooling,mesa,metal2vulkan}`, `migration/format2/soc-seed`, the `ios-27.2.1-24B156` profile, and `kits/NativePrelink`.
- Dropped: the iPadOS 18 profile, its configs, its patches and DitingPlatform24, plus `platform-firmware` (diting's UEFI), `userland` and `tests`.
- Dropped, because they write to the phone's storage: `flash-userdata-image`, `install-diting-*`, `install-ipados18-ufs`, `expand-diting-ufs-data`, `sync-diting-os-for-update`, the userdata, sparse and data-window builders, and `plan-diting-ios27-layout`.
- Also dropped: helpers used only by iPadOS 18 (`*adt_contract`, `*touch_contract`, `finalize-*-adt`, `*rootful_policy`, `*boot_command_line`).
- Renamed: every board-level `diting` file in `scripts/` and `configs/` is now `pong` (for example `build-pong-ios27*.py`, `pong_memory.py`, `pong_ios27_defconfig`), and all references were updated.
- Not renamed, on purpose: the shared SM8475 driver ABI. That covers the `drivers/Diting*` directories and classes, the `diting_*` boot-args, the `diting,*` DT/ADT properties, the `DITING_*`/`XNU_DITING_*` macros, `PONGFAT1`, the `libDitingUfs27.a` path and `DitingPlatformHelpers`. The kernel patches and drivers depend on these names. diting kept the older pong names for the same reason.

### Device tree: `dts/pong.dts`, built from the live fdt
- **Identity:** model "Nothing Phone (2)", compatible `nothing,phone2`/`qcom,cape`, msm-id 0x212/0x213/0x21c, board-id 0x1000b.
- **Memory:** 6 live banks, 12 GiB.
- **Reserved memory:** all 41 static regions are generated from the live FDT:
  - ADSP at 0x85700000/0x2800000;
  - video_region at 0x9fd00000;
  - zap at 0x8B91A000;
  - splash at 0xB8000000/0x2B00000;
  - ramoops at 0x85200000;
  - oem_vm at 0xBB000000.
- **Touch:** the diting ST61Y/GT9916S `xiaomi_touch` node is replaced by Goodix Berlin-D `touchscreen@0` on SE4. AVDD is `ldoc3` (pm8350c_l3, 2.7 V) and IOVDD is `ldoc12` (1.8 V); diting used GPIO71 and ldoc2. Reset is gpio20, IRQ gpio21, and the axes are 1080x2412.
- **Panels:** the Xiaomi L12 36/42 panels are replaced by NT37705 and RM692E5, copied verbatim from the live FDT (phandles mapped to `&tlmm`, supply phandles dropped).
- **New nodes:**
  - TFA98xx at 0x34/0x35 on I2C 0xa94000, with resets on gpio1 and gpio89;
  - the SE20 BT UART and `bt_qca6490` (gpio81/82);
  - the pmic_glink battery charger, with pong's thermal table.
- **Fingerprint:** goodix (gpio40/41) is disabled.
- **Unchanged from diting, because the live tree matches:**
  - buttons: PON 0x13, vol-up PM8350 GPIO6 at PPID 0x18d;
  - USB;
  - UFS (as a description only);
  - the PCIe0 GPIOs 80/94/95/96;
  - the PCIe PHY sequence, which is byte-identical to the live one.
- **Check:** `dtc` compiles the tree, and `pong_memory.load_memory_map` matches its banks.

### Configs
- `pong-memory-sm8475.json` is generated from fdt.dtb: 6 banks, 41 reserved regions and 14 allocatable runs. It keeps diting's 3 UEFI `firmware_reserved` ranges, conservatively.
- `pong-display-sm8475.json`:
  - panel: 1080x2412, 69x156 mm;
  - timings: h 100/92/8, v 14/22/2 (vtotal 2450), DSI 897 MHz;
  - DSC: 10 bpc, 8 bpp, slices 540x12, 2 per packet;
  - backlight: 10 to 4095 (default 1638, HBM 4080), inverted DBV;
  - alternate panel: RM692E5 is noted.
- `pong-power-sm8475.json`: pong board and sources. No ADSP relocation is needed. The firmware is split as `adsp.mdt` plus `b00..b25`.
- `pong-wifi-sm8475.json`: pong firmware names and sizes (amss.bin, amss20.bin, m3.bin, regdb.bin, bdwlan.elf, 194 bdwlan/bdwlang variants, WCNSS_qcom_cfg.ini), and the RAM firmware source.
- `pong-usb-sm8475.json`: labelled as measured on diting.

### Drivers (diting copies)
- **Panel geometry is now pong's:** 1080x2412, stride 4320, vtotal 2450, in:
  - `DitingAdreno` (Scanout, ScanoutPixels, GPU test state);
  - `DitingPower` (PanelTear, PanelRefreshProtocol, DisplayRefresh, DisplayPresentation);
  - dot pitch 69 mm.
- **DitingPanelPlans:** pong's ADT model words resolve to `Panel::NT37705`, so no Xiaomi DCS mode streams are sent; the vendor's NT37705 bytes go out only with `pong_hz` (docs/gpu.md).
- **NativeUfs:** `gHost.writable` is forced false unless the build defines `PONG_ALLOW_UFS_WRITES`. That covers Data, the 56 GiB log ring and every other write.
- **New `drivers/NativeHid27`:** holds `NativeHidInput27.cpp` and `DitingButtons27.cpp`, unchanged from DitingTouch.
- **PongTouch:** `drivers/PongTouch/PongTouch27.cpp` (another agent) replaces `DitingTouch27.cpp` in the build.
- **NativeRamBlock:** now compiled into the kernel. It gets `patches/wifi/series` (0001 volatile seed) applied to a private copy, and builds with `DITING_RAM_BLOCK_VOLATILE_ONLY=1`.

### Kernel patches
- `diting-ramoops-console.patch`: `DITING_RAMOOPS_PHYS_BASE` is 0x85400000, the console zone of pong's ramoops, which Android shows as `/sys/fs/pstore/console-ramoops-0` after a restart. XNU appends to the record that BootShim and the UEFI start there. The driver builder's `XNU_DITING_RAMOOPS_BASE` matches.

### Build scripts
- **`build-pong-ios27-bootimg.py`:**
  - ufshc is left out of the ADT; `--ufs-readonly-probe` puts it back for a read-only probe;
  - it refuses `diting_ufs_readwrite=1`;
  - `--ram-image` is the hook for the RAM OS image;
  - PongStage.efi is loaded before DarwinBoot; the full boot adds the RAMDisk, PackedRAMDisk and PongFirmware slots, the `data.seed` initrd and `kernel.macho.fwpack`; `--window-test` adds none of them;
  - the window size comes from board.toml;
  - physical-model is "Nothing Phone (2)";
  - the live DTB defaults to `work/phone-facts/fdt.dtb`;
  - output is `pong-ios27-boot.img`, marked `fastboot boot only`.
- **`build-pong-ios27-drivers.py`:** the `/home/dddqmmx` paths are replaced by `PONG_ADRENO_FIRMWARE` (default: pong's pulled blobs), `PONG_WIFI_STAGE` and `PONG_ATH_SHARED_INC`.
- **`pong_panel_contract.py`:** rewritten for NT37705/RM692E5. It checks out against the live DTB.

### board.toml
- **Removed:** the iPadOS override, `[userdata]` (UFS geometry), and every flash step.
- **Window:** `owned_memory_size` is 7 GiB (`0x1C0000000`).
- **DRAM:** `dram_size` is 12 GiB.
- **Firmware:** `Platforms/Nothing/pongPkg`.
- **Args removed:** `native-source-storage=1`, `diting_ufs_readwrite=1`, `diting_touch=1` and `diting_panel_hz=120`.
- **Args added:** `rd=md0`, `pong_ram_root=1` and `diting_allow_unauthenticated_root=1`.
- **New `[ram_boot]` hook table.**

## Still to confirm on the phone, or not built yet
1. **No pong UEFI exists.** The `pongPkg` FD needs the pong DT, an NT37705 GOP at 1080x2412 on 0xB8000000, and PongStage.efi. diting's FD must not be used. The Android v4 boot template (`PONG_BOOT_TEMPLATE`/`DITING_BOOT_TEMPLATE`) is still unresolved.
2. **A 7 GiB XNU window is unproven** on SM8475 (diting proved 4 GiB). Run the empty-md0 `fastboot boot` test first. The UEFI `firmware_reserved` ranges also need a read-only memory-map dump.
3. **The `pong_ram_root=1` branch has no consumer yet.** These parts are not written:
   - the XNU mount patch, component 5;
   - DarwinBoot resident ramdisk and PackedRAMDisk support;
   - the NativeRamBlock dual RAMDisk/PackedRAMDisk change;
   - hiding `rd=md0` from launchd.

   `packed_data_ramdisk = true` is set but has not been checked against the core.
4. **ADSP and Wi-Fi firmware have no RAM path.** The drivers read either a UFS PWF2 pack (now impossible) or a builtin blob. Until PongStage or builtin packing delivers the squashed `adsp.mdt+bNN` and the qca6490 set, battery and Wi-Fi will not come up. The ath11k object (`PONG_WIFI_STAGE`) comes from another owner.
5. **GPU:** off by default for the first boots. The driver matches the FDT (`scripts/check-pong-gpu.py`). The iOS 27 user stack has a recipe but is not built: it needs a Mac with Xcode 27, and the trust-cache step is open. See `docs/gpu.md`, also for the GopFramebuffer pin that the driver build needs.
6. **Display:**
   - the refresh rate the UEFI/ABL leaves on NT37705 (`vsync=120` is assumed);
   - the `DitingDisplayPresentation` pipe words (2x540 split, 0x237ff, UNPACK 0x03020001);
   - DCS backlight byte order on NT37705;
   - RM692E5 units.
7. **Touch:** everything in `drivers/PongTouch/README.md`: GENI or bit-bang, MISO pin, AVDD voltage, orientation.
8. **SoC values taken from diting, not read from pong:**
   - IPCC/SMP2P/GLINK ids;
   - CPU frequency caps 1.80/2.50/3.00 GHz;
   - the PCIe subsystem id;
   - the USB PHY/regulator table;
   - SMMU match-groups 120.
9. **Not supported yet:** TFA98xx audio (diting's audio path was AW88261 and TFA has no driver here), haptics (`haptic_hv`), Glyph LEDs (AW20036) and NFC. BT has a driver, off by default and not yet run on a phone (`drivers/PongBluetooth`).
10. **PongTouch symbols:** `qualify_kernel_link` still lists the expected driver symbols by their diting names. Check that PongTouch exports the same `native_touch_*` set.
