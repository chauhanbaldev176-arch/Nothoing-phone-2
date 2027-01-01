# pong UEFI firmware (pongPkg) and the `fastboot boot` template

Nothing Phone (2) "pong", SM8475, 12 GiB. RAM-only: the image is only ever sent with `fastboot boot`.
Nothing here flashes anything. **The image has not been booted on a pong.**

## What this is
- `pongPkg/` is a port of UniXNU-diting's `ditingPkg`, installed into the firmware tree as
  `Platforms/Nothing/pongPkg`. It is built on diting's base tree: Emilelu/uefi-mondrian at
  `e06211de59325bbd086c312324bdbf40e21d1045`, with submodules Common/Mu, Common/Mu_OEM_Sample,
  Mu_Basecore and Silicium-ACPI.
- Changes from ditingPkg:
  - **Memory map** (`Library/MemoryMapLib`):
    - the 41 static reserved-memory regions from pong's live FDT;
    - the UEFI system area uses Mu-Silicium's pong layout: FD at `0xA7100000`, and the Log Buffer on the live `bootloader_log_region@a7605000`;
    - ABL staging is `0xA8000000-0xB8000000`;
    - "Display Reserved" is the splash at `0xB8000000`;
    - the DXE heap is `0xC7000000`;
    - "XNU RAM" is the 9 GiB run `0x840000000-0xA80000000`, which covers 2 live banks.

    `check-memory-map.py` checks the map against `configs/pong-memory-sm8475.json`: no overlaps, every descriptor inside a live bank, and every reserved region covered.
  - **Framebuffer:** SimpleFbDxe at 1080x2412, 32 bpp, which gives stride 4320.
  - **DTB:** the pong hardware DTB is embedded. `scripts/build-pong-hardware-dtb.py` builds it from `dts/pong.dts` and writes `pongPkg/FdtBlob/sm8475-nothing-pong.dtb`. The same bytes are also appended to the kernel slot.
  - **SMBIOS and UniXNU model:** "Nothing" / "Phone (2)" / "pong".
  - **USB device:** diting's FD has **no** USB device driver. pongPkg adds the open-source generic `SamsungPkg/Drivers/UsbfnDwc3Dxe`, which produces `EFI_USBFN_IO_PROTOCOL`, with a pong `PlatformUsbfnLib`:
    - DWC3 at `0x0A600000`, high speed;
    - VID:PID `18D1:D00D`;
    - the UTMI width is kept as ABL left it;
    - the PHY, clocks and repeater are not touched; ABL left them up after fastboot.

    Nothing in this FD uses the protocol yet. PongStage.efi (tools/pongstage) is the intended client.
  - **Blob-free:**
    - `Include/RAW.inc` is empty. diting embedded Qualcomm `Binaries/pong/RawFiles` configs there, but no driver reads them.
    - The `Binaries` submodule is not needed.
    - No OneCrypto or prebuilt BaseTools are used.
    - The FD has 58 FFS files: drivers built from source, plus the DTB and the Silicium BMPs.
  - **Ramoops dump** (`pong-ramoops-pmsg.patch`): base `0x85200000`, pong's ramoops. diting used `0xA7000000`.
  - **Kept from diting as is:**
    - `darwin-boot-diting.patch`: Darwin 24+ boot_args with a 1024-byte command line;
    - `diting-keypad-unused-state.patch`;
    - AdvLogDxe;
    - the Mondrian test apps;
    - ConfigurationMapLib.
- `MONDRIAN_INITRD_DISK_ENABLED=0`: MondrianBootMemoryDxe scans for `MONDRIANFAT1` and is left out of the FD. As on diting, the PONGFAT1 initrd is published by UniXNURamDiskDxe from the SEC initrd HOB.

## Build (this machine, no sudo)
One-time host setup, already done under `$HOME/hakios/fw-build`:
```
apt-get download nasm acpica-tools python3-pip-whl; dpkg-deb -x <deb> sysroot   # nasm 3.01, iasl 20251212
python3 -m venv --without-pip venv; venv/bin/python3 <pip.whl>/pip install <pip.whl>
venv/bin/pip install -r uefi-mondrian/pip-requirements.txt
git clone --filter=blob:none https://github.com/Emilelu/uefi-mondrian.git; git checkout e06211de...
git submodule update --init --depth 1 Common/Mu Common/Mu_OEM_Sample Mu_Basecore Silicium-ACPI
git -C Mu_Basecore submodule update --init --depth 1 --recursive
curl 'https://android.googlesource.com/platform/system/tools/mkbootimg/+/refs/heads/main/mkbootimg.py?format=TEXT' | base64 -d > mkbootimg/mkbootimg.py
```
Then run `platform-firmware/build-fw.sh [RELEASE|DEBUG]`. It does the following:
1. Links pongPkg into the tree, copies `pong.toml` to `Resources/Configs/`, runs the DTB preflight, and runs `check-memory-map.py`.
2. Applies diting's source patches and CI edits through `apply-source-edits.py`: the DxeMain AdvancedLoggerLib, the logger latch retry, and the DarwinBoot DEBUG mirrors.
3. Builds BaseTools from source with make.
4. Runs a plain EDK II `build -t CLANGPDB` with `/usr/bin/clang` 21, the same way UniXNU `firmware.py` does. The Mu patches are applied for the build and reverted afterwards.
5. Builds BootShim with `FD_BASE=0xA7100000`, then runs `make-bootimg.py`. That script runs the unmodified AOSP `mkbootimg.py` under `python3 -I`, with its GKI-signing import stubbed out.
6. Builds the boot-volume drivers into `fw-build/out`. `PongStage.efi` comes from `tools/pongstage/PongStage.dsc`. `DarwinBoot.efi` comes from a private clone `fw-build/DarwinBoot` at the pin, with replace-in-ram and `patches/ramroot/0001` applied.

`build-pong-ios27-bootimg.py` needs `mformat`/`mcopy`. Install them without sudo the same way: `apt-get download mtools; dpkg-deb -x mtools_*.deb sysroot`, then put `fw-build/sysroot/usr/bin` on PATH.

## Results (2026-12-22, RELEASE)
- Build time is 85 s. FVMAIN uses 2.81 MB, and FVMAIN_COMPACT uses 0.48 MB of the 3 MiB FD.
- `fw-build/out/SILICIUM_UEFI.fd`: 3,145,728 B, sha256 `b9f35f9ce4a68396c7a36f74d63588f6d24ab00c41e289a3f9dbd64f77ece638`.
- `fw-build/out/pong-uefi-template.img`: 491,520 B, sha256 `7882bb528be2f649116bf4ba8189b0529e92ad08a64d76102a224d064ead6423`. Contents:
  - Android boot header v4;
  - os_version and os_patch_level word 0;
  - empty cmdline;
  - kernel = gzip(112 B BootShim + FD) + pong DTB, with ARM64 header text_offset 0xA7100000;
  - empty ramdisk.

  The checks confirmed the FD and DTB bytes, and two builds gave the same sha256.
- To use the template: `scripts/build-pong-ios27-bootimg.py --template fw-build/out/pong-uefi-template.img`, or set `DITING_BOOT_TEMPLATE`. It fills the ramdisk with PONGFAT1.
- The UniXNU core can also build it from board.toml `[firmware]`. That needs `Resources/Configs/pong.toml` in the checkout and `Platforms/Nothing/pongPkg`.

## Not verified / open
- **Nothing has run on hardware.** Not yet checked: whether ABL accepts the image, the FD placement at 0xA7100000, whether ABL's staging really falls inside 0xA8000000-0xB8000000 on pong, and the splash format and stride.
- **USB:** this depends on ABL leaving the eUSB2 PHY configured. There is no cold PHY bring-up and no VBUS sense. The driver soft-resets the PHY through GUSB2PHYCFG, and that may break the link without the Qualcomm PHY init.
- **Memory banks not mapped:** `0xF1400000`, `0x800000000` and `0x839F00000` are left to RamPartitionDxe, as on diting. DXE may allocate inside the 0x840000000 run that the XNU window is carved from. A read-only dump of the memory map is needed.
- **Not in this FD:** an NT37705 GOP. SimpleFb only reuses the ABL splash. PongStage.efi is in the boot volume, not the FD. Its USB path needs Qualcomm's protocol, which this FD does not have (see tools/pongstage/README.md).
