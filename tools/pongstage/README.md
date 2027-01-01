# PongStage: the root image goes into RAM over USB

PongStage.efi runs before DarwinBoot. It never writes the phone's storage. It does four things:

1. It reserves the XNU window, 7 GiB by default. It takes the lowest 2 MiB aligned address in the largest free run of write-back RAM, which on pong is the 9 GiB run at 0x840000000. The memory type is EfiLoaderCode and the size is the window plus 2 MiB.
2. It acts as a small fastboot server on `EFI_USBFN_IO_PROTOCOL`, the protocol pongPkg's `UsbfnDwc3Dxe` (from SamsungPkg) produces. It shows up as `18d1:d00d`, high speed only, with product `pongstage`.
3. It receives the root image in chunks of up to 768 MiB at window + 128 MiB. Each chunk is checked against a CRC-32 from the host. A bad chunk is not counted, and the host sends it again.
4. On `oem boot`, it checks the CRC of the whole image again. It then publishes `PONG_RESIDENT_TABLE` (`PongResident.h`) as an EFI configuration table and returns. UniXNU's menu then boots the xnu entry. DarwinBoot, with `patches/ramroot/0001`, uses that window as it is and sets `/chosen/memory-map/RAMDisk` to the image.

| File | What it is |
|---|---|
| `PongStage.c`, `PongStage.inf` | The UEFI application (edk2/Mu, CLANGPDB). |
| `PongStageCore.h` | CRC, window choice, hex parsing, the command and chunk state machine, and the USB descriptors with the EP0 setup answers (`PongSetup`). It has no UEFI code and is tested on the host. |
| `PongResident.h` | The hand-off table. Patch 0001 carries a copy, and the tests check that the two are identical. |
| `send.py` | The host driver. It uses `/mnt/c/platform-tools/fastboot.exe` by default. |
| `tests/run.sh` | The host tests. |

## Use

```sh
# The first on-phone test: a 7 GiB window, no image, XNU only. XNU should stop at "waiting for root".
tools/pongstage/send.py --boot-img out/pong-ios27-boot.img --window 7G --window-test
# The full boot: the root image becomes md0.
tools/pongstage/send.py --boot-img out/pong-ios27-boot.img IMAGE.apfs
```

- `send.py` refuses every fastboot verb except `boot` (once, to ABL), `getvar`, `oem` and `stage`.
- Before it sends any `oem` command, it waits until `getvar product` says `pongstage`.
- `oem memmap` prints the firmware's free runs as `(bootloader)` lines, so a failed window can be diagnosed.

**Window test without USB:** if PongStage's USB path does not work, give PongStage the load options `window=0x1C0000000 window-test`. It then reserves the window, publishes an empty table and returns, with no host involved.

## What the boot image contains

`scripts/build-pong-ios27-bootimg.py` does all of this:

- **The PongStage driver.** `EFI/UniXNU/PongStage.efi`, loaded by `unixnu.toml` before DarwinBoot with `args = "window=<owned_memory_size>"`, plus ` window-test` with `--window-test`.
- **The ADT slots (full boot only).** `/chosen/memory-map` has `RAMDisk` and `PackedRAMDisk` (16 zero bytes each) and `PongFirmware`. `--window-test` emits none of them.
- **The seed.** `--data-seed` (a DBRDISK1 file) is copied as `data.seed` and set as the entry's `initrd`. The full boot refuses to build without it.
- **The firmware pack.** `build/pong/fwpack.bin` is copied as `kernel.macho.fwpack`. DarwinBoot (0001) loads it above the image and fills `PongFirmware = {pa, bytes}`.

## Tested on the host

`tests/run.sh` covers these and passes:

- CRC-32 values, including incremental CRCs.
- Window choice on pong's iomem runs.
- The hand-off table bounds.
- Hex parsing.
- EP0 setup answers: device, config, string and qualifier descriptors cut to `wLength`, `SET_CONFIGURATION`, and stalls for BOS, vendor and unknown requests.
- A full command session: chunks out of order, a bad CRC followed by a resend, a short download, too big, past the end, `flash`/`erase` refused, and the window test.
- `send.py`: chunk planning, the RAM-only verb guard, an upload with a retry against a fake PongStage, and a refusal to talk to ABL.

`PongStage.efi` (`PongStage.dsc`) and the patched DarwinBoot.efi build with edk2 CLANGPDB and `-Werror` in `platform-firmware/build-fw.sh` step 6.

## Not tested on hardware (nothing here has run on a phone)

- **USB on `UsbfnDwc3Dxe`.** It builds, but has never enumerated. `UsbfnDwc3Dxe` handles only `SET_ADDRESS` itself, so PongStage answers every other setup packet. The PHY is left as ABL set it, so USB needs ABL to have served fastboot just before (`PlatformUsbfnLib`). Each bulk transfer is one 1 MiB TRB, done one after another.
- **Throughput.** It has not been measured. HakiOS saw about 31 MB/s on the Qualcomm stack, so 3.5 GiB takes about 2 minutes. The DWC3 path may be different.
- **Watchdog.** `SetWatchdogTimer(0)` stops UEFI's 5-minute timer. Nothing pets a hardware or hypervisor watchdog. That relies on the FD having turned it off.
- **Handing USB over.** `StopController()` on the UsbFn protocol is followed by DarwinBoot's own USB handover (`UsbOwnership.h`). How the two interact is unknown.
- **The window itself.** Whether a 7 GiB window starts XNU on SM8475 is the gating risk from the design: it failed on mondrian. `--window 4G` is the fallback that has worked on diting.
- **Kernel size.** The kernel and its BSS must end below window + 128 MiB, or DarwinBoot fails with `KERNEL OVER IMAGE`. The size of the 24B156 kernel collection with its BSS was not measured.
