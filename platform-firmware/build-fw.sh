#!/bin/sh
# Build the pong UEFI FD (CLANGPDB) and the `fastboot boot` v4 template, without stuart, sudo or blobs.
# Mirrors refs/UniXNU scripts/unixnu/firmware.py (plain EDK II `build` with -D defines) plus the
# diting CI source edits. Usage: build-fw.sh [RELEASE|DEBUG]   (env FW=/path/to/fw-build)
# USBFN=1 adds the USB device driver (PongStage upload). Off by default: the window test has no use for it, and a
# controller whose clocks ABL stopped would hang the boot.
# QEMU=1 writes out-qemu/ instead: the same firmware with QEMU virt's GIC addresses, for fw-qemu.sh only. Never for the phone.
set -eu
TARGET=${1:-RELEASE}
HERE=$(cd "$(dirname "$0")" && pwd)
DEVICE=$(dirname "$HERE")
FW=${FW:-$HOME/hakios/fw-build}
UEFI=$FW/uefi-mondrian
EDK2=$UEFI/Mu_Basecore
OUT=$FW/out QPCD=
[ -z "${QEMU:-}" ] || { OUT=$FW/out-qemu; QPCD="--pcd gArmTokenSpaceGuid.PcdGicDistributorBase=0x08000000 --pcd gArmTokenSpaceGuid.PcdGicRedistributorsBase=0x080A0000"; }
export PATH="$FW/sysroot/usr/bin:$FW/venv/bin:$PATH"   # nasm + iasl from apt-get download; edk2-pytool venv

# 1. pongPkg, its FD config and the pong DTB (preflight writes pongPkg/FdtBlob/sm8475-nothing-pong.dtb).
mkdir -p "$UEFI/Platforms/Nothing" "$FW/tree" "$UEFI/Resources/DTBs"
rm -rf "$UEFI/Platforms/Nothing/pongPkg"
if [ -z "${QEMU:-}" ]; then ln -s "$HERE/pongPkg" "$UEFI/Platforms/Nothing/pongPkg"; else
  cp -r "$HERE/pongPkg" "$UEFI/Platforms/Nothing/pongPkg"
  sed -i 's/{"APSS_HM", *0x17000000, 0x02000000/{"QEMU GIC", 0x08000000, 0x00800000/' "$UEFI/Platforms/Nothing/pongPkg/Library/MemoryMapLib/MemoryMapLib.c"
  sed -i '/INF .*Keypad.*Dxe/d' "$UEFI/Platforms/Nothing/pongPkg/Include/DXE.inc"   # PMIC buttons
fi
cp "$HERE/pong.toml" "$UEFI/Resources/Configs/pong.toml"
(cd "$FW/tree" && UNIXNU_UEFI="$UEFI" UNIXNU_DEVICE="$DEVICE" python3 "$DEVICE/scripts/build-pong-hardware-dtb.py" >/dev/null)
cp "$FW/tree/build/pong/pong.dtb" "$UEFI/Resources/DTBs/pong.dtb"
python3 "$HERE/check-memory-map.py"

# 2. Source edits diting's CI makes (idempotent): DXE logger buffer, logger latch retry, DarwinBoot mirrors,
#    Darwin 24+ boot_args ABI, pong ramoops base, keypad idle reset.
for p in darwin-boot-diting.patch pong-ramoops-pmsg.patch diting-keypad-unused-state.patch; do
  git -C "$UEFI" apply --reverse --check "$HERE/$p" 2>/dev/null || git -C "$UEFI" apply "$HERE/$p"
done
python3 -I "$HERE/apply-source-edits.py" "$UEFI"

# 3. BaseTools from source (no prebuilt Mu-Basetools ext_dep).
[ -x "$EDK2/BaseTools/Source/C/bin/GenFw" ] || make -C "$EDK2/BaseTools/Source/C" -j"$(nproc)" >"$FW/basetools.log" 2>&1
CONF=$FW/edk2-conf; mkdir -p "$CONF"
for n in target tools_def build_rule; do [ -f "$CONF/$n.txt" ] || cp "$EDK2/BaseTools/Conf/$n.template" "$CONF/$n.txt"; done

# 4. Board Mu patches (applied for the build, reverted after), then EDK II build.
FD_BASE=0xA7100000 FD_SIZE=0x300000
PACKAGES="$UEFI:$EDK2:$UEFI/Platforms/Nothing:$UEFI/Platforms/Xiaomi:$UEFI/Common/Mu:$UEFI/Common/Mu_OEM_Sample:$UEFI/Silicon/Qualcomm:$UEFI/Silicon/Silicium:$UEFI/Silicon/Samsung:$UEFI/Silicium-ACPI:$UEFI/Silicium-ACPI/Platforms/Xiaomi:$UEFI/Silicium-ACPI/Silicon/Qualcomm"
PATCHES="AsmMacroLib Auth-Service Boot-Manager Timer Usb-Bus"
for p in $PATCHES; do git -C "$EDK2" apply "$UEFI/Resources/MuPatches/$p.patch"; done
trap 'for p in $PATCHES; do git -C "$EDK2" apply --reverse "$UEFI/Resources/MuPatches/$p.patch"; done' EXIT
cd "$UEFI"
env WORKSPACE="$UEFI" EDK_TOOLS_PATH="$EDK2/BaseTools" CONF_PATH="$CONF" PACKAGES_PATH="$PACKAGES" \
    PYTHON_COMMAND=python3 CLANG_BIN=/usr/bin/ SOURCE_DATE_EPOCH="$(git log -1 --format=%ct)" \
    PATH="$EDK2/BaseTools/BinWrappers/PosixLike:$EDK2/BaseTools/Source/C/bin:$PATH" \
    build -p Platforms/Nothing/pongPkg/pong.dsc -a AARCH64 -b "$TARGET" -t CLANGPDB -n "$(nproc)" \
      $QPCD -D PONG_USBFN=${USBFN:-0} -D FD_BASE=$FD_BASE -D FD_SIZE=$FD_SIZE -D FD_BLOCKS=0x300 -D DEVICE_MODEL=0 -D ENABLE_SECUREBOOT=0 \
      -D MEMORY_PROTECTION=TRUE -D SHIP_MODE=FALSE -D BUILDID_STRING=UniXNU-Pong -D MONDRIAN_INITRD_DISK_ENABLED=0 \
      >"$FW/firmware-$TARGET.log" 2>&1 || { tail -40 "$FW/firmware-$TARGET.log"; exit 1; }
FD=$UEFI/Build/pongPkg/${TARGET}_CLANGPDB/FV/SILICIUM_UEFI.fd
[ "$(stat -c %s "$FD")" -eq $((FD_SIZE)) ] || { echo "$FD is not $FD_SIZE bytes" >&2; exit 1; }

# 5. BootShim for the pong FD_BASE, then the v4 `fastboot boot` template (AOSP mkbootimg.py, isolated).
rm -f "$UEFI/BootShim/BootShim.elf" "$UEFI/BootShim/BootShim.bin"
make -s -C "$UEFI/BootShim" REQUIRES_KERNEL_HEADER=1 FD_BASE=$FD_BASE FD_SIZE=$FD_SIZE
mkdir -p "$OUT"
cp "$FD" "$OUT/SILICIUM_UEFI.fd"
python3 -I "$HERE/make-bootimg.py" --fd "$FD" --shim "$UEFI/BootShim/BootShim.bin" --dtb "$UEFI/Resources/DTBs/pong.dtb" \
    --mkbootimg "$FW/mkbootimg/mkbootimg.py" -o "$OUT/pong-uefi-template.img"
sha256sum "$OUT/SILICIUM_UEFI.fd" "$OUT/pong-uefi-template.img"

# 6. The boot-volume EFI drivers, outside the FD: PongStage.efi (tools/pongstage) and the iOS 27 DarwinBoot
#    (UniXNU/DarwinBoot at the configs/pong-ios27-inputs.toml pin + darwinboot-replace-in-ram + ramroot 0001).
EDKENV="WORKSPACE=$FW/pongstage-ws EDK_TOOLS_PATH=$EDK2/BaseTools CONF_PATH=$CONF PYTHON_COMMAND=python3 CLANG_BIN=/usr/bin/"
EDKPATH="$EDK2/BaseTools/BinWrappers/PosixLike:$EDK2/BaseTools/Source/C/bin:$PATH"
mkdir -p "$FW/pongstage-ws" "$FW/darwinboot-ws"
(cd "$FW/pongstage-ws" && env $EDKENV PATH="$EDKPATH" PACKAGES_PATH="$EDK2:$DEVICE/tools" \
   build -p pongstage/PongStage.dsc -a AARCH64 -b "$TARGET" -t CLANGPDB -n "$(nproc)" >"$FW/pongstage-$TARGET.log" 2>&1) \
  || { tail -40 "$FW/pongstage-$TARGET.log"; exit 1; }
cp "$FW/pongstage-ws/Build/PongStage/${TARGET}_CLANGPDB/AARCH64/PongStage.efi" "$OUT/PongStage.efi"
DB=$FW/DarwinBoot
PIN=$(sed -n '/name = "DarwinBoot"/,/^$/s/^revision = "\(.*\)"/\1/p' "$DEVICE/configs/pong-ios27-inputs.toml")
[ -d "$DB/.git" ] || git clone -q https://github.com/UniXNU/DarwinBoot.git "$DB"
git -C "$DB" checkout -q -f "$PIN" && git -C "$DB" clean -qfd   # our private clone: always rebuilt from the pin
git -C "$DB" apply "$DEVICE/patches/components-ios27/darwinboot-replace-in-ram.patch"
git -C "$DB" apply "$DEVICE/patches/ramroot/0001-darwinboot-pongstage-resident-root.patch"
git -C "$DB" apply "$DEVICE/patches/ramroot/0004-darwinboot-lone-resident-ramdisk.patch"
(cd "$FW/darwinboot-ws" && env $EDKENV WORKSPACE="$FW/darwinboot-ws" PATH="$EDKPATH" \
   PACKAGES_PATH="$EDK2:$DEVICE/../refs/UniXNU/package:$DB" \
   build -p DarwinBootPkg/DarwinBoot.dsc -a AARCH64 -b "$TARGET" -t CLANGPDB -n "$(nproc)" >"$FW/darwinboot-$TARGET.log" 2>&1) \
  || { tail -40 "$FW/darwinboot-$TARGET.log"; exit 1; }
cp "$FW/darwinboot-ws/build/DarwinBoot/${TARGET}_CLANGPDB/AARCH64/DarwinBoot.efi" "$OUT/DarwinBoot.efi"
sha256sum "$OUT/PongStage.efi" "$OUT/DarwinBoot.efi"
