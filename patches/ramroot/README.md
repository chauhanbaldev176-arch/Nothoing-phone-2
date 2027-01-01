# patches/ramroot: root on md0, Data on volatile NativeRamBlock

These patches implement components 2, 3 (rd=md0 hidden), 4 and 5 of `work/ram-boot-design.md`. `series` gives the order and the tree each patch applies to. Apply every patch with `patch -p1`.

## The patches

### 0001: DarwinBoot

- **Base tree.** The iOS 27 DarwinBoot that diting uses: `https://github.com/UniXNU/DarwinBoot` at `3c757340` (the `configs/pong-ios27-inputs.toml` pin) plus `patches/components-ios27/darwinboot-replace-in-ram.patch`. The patch was rebased onto that tree from DarwinBoot24, the iPadOS 18 loader. That tree has no `diting-allocatable-ram` check, so the PongStage window is trusted once `PongResidentValid` passes.
- **The firmware pack.** It reads `kernel.macho.fwpack` and checks the `PFW1` header and total. It places the pack after the root policies and fills `/chosen/memory-map/PongFirmware = {pa, bytes}`.
- **Using PongStage's window.** When PongStage's `PONG_RESIDENT_TABLE` is present, DarwinBoot takes the window as it is. It checks that the window lies in one `diting-allocatable-ram` range and never frees it. The table's window size replaces the ADT's `darwinboot-memory-size`.
- **Memory layout.** The kernel and BSS sit below the image, at window + 128 MiB. boot_args, the ADT, the seed, the trust cache and the trampoline go above the image. All of it stays below topOfKernelData, which XNU md0 requires (`ml_static_ptovirt`). The image itself is neither zeroed nor copied.
- **Both ADT slots.** The ADT may now carry both `RAMDisk` and `PackedRAMDisk`. `RAMDisk` gets the resident image. `PackedRAMDisk` gets the request initrd, which is the seed.
- **No image.** With no image (the window test, or no PongStage), the empty `RAMDisk` slot is renamed `RAMDisk-absent` so that XNU makes no md0 of {0, 0}.
- **Check done.** It builds with edk2 CLANGPDB and `-Werror` (`platform-firmware/build-fw.sh` step 6, output `fw-build/out/DarwinBoot.efi`).

### 0002: XNU, behind the boot-arg `pong_ram_root=1`

- **`kern_exec.c` (`diting_ios27_mount_volumes`).**
  - It runs without `native-source-storage`.
  - It skips the OS bind and the SystemOS union mount.
  - It keeps `dyld_flags |= 8` and `native_diting_publish_boot_manifest(os_uuid, sys_uuid)`.
  - It mounts Data (UUID `24B15600-...`) from NativeRamBlock with `native_ram_block_volume_device`, instead of UFS.
  - It keeps the `/private/preboot` Cryptexes binds and the MobileGestalt cache drop.
- **`bsd_init.c`.** The unsealed md0 root is accepted only when the root is read-only and both `pong_ram_root=1` and `diting_allow_unauthenticated_root=1` are set.
- **`kern_sysctl.c`.** `rd=md*` is hidden from `kern.bootargs`, so that launchd does not take the restore path (HakiOS 0006 did the same).
- **Check done.** The hunk context comes from `diting-ios27-ufs-systemos-data-mount.patch` itself and from vanilla xnu-12377 `kern_sysctl.c`. It was checked with `git apply --check` on that context only. It has **not** been checked on the real arm64e baseline plus series, and it has not been compiled.

### 0003: NativeRamBlock

When both `RAMDisk` and `PackedRAMDisk` exist, NativeRamBlock now uses `PackedRAMDisk` as its seed instead of refusing to start. `RAMDisk` stays with md0. The patch applies on top of `patches/wifi/series` (checked with `patch`).

## Not wired in yet (other owners)

- **The driver build.** `scripts/build-pong-ios27-drivers.py` applies only `patches/wifi/series` to its NativeRamBlock copy. It must also apply 0003.
- **The XNU patch series.** The XNU series in `board.toml` (`device:patches/xnu-ios27/series`) must get 0002 after `diting-ios27-ufs-systemos-data-mount.patch`.

## Not tested on hardware

None of these patches has run.

- **The dyld flag.** It is unknown whether `dyld_flags` bit 8 is right for a merged root. It was copied from the union mount path.
- **The Data volume.** It is unknown whether APFS publishes the Data volume on NativeRamBlock within the 5 s that `native_ram_block_volume_device` waits.
- **The md0 root.** It is unknown whether Apple's APFS accepts a container on md0 as root with this boot-arg set.
- **Image size.** md0 limits the image to under 4 GiB (memdev's page count is 32-bit), and PongStage enforces that limit.
- **UFS write guard.** There is no kernel panic for UFS writes in this mode. Patch 0002 relies on NativeUfs's `writable=false` and on ufshc being left out of the ADT.
