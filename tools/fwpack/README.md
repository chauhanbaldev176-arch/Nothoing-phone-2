# fwpack: pong RAM firmware pack (PFW1)

Under pong's RAM-only boot nothing is read from UFS, so the ADSP and Wi-Fi drivers cannot use
diting's `sda37` PWF2 pack. `fwpack.py` builds one zlib-compressed pack from the read-only phone
extract. The pack travels in the PONGFAT1 boot volume, and the drivers read it from RAM.

```
python3 -I tools/fwpack/fwpack.py selftest [--sample /tmp/x.pfw]
python3 -I tools/fwpack/fwpack.py build --src ../work/phone-facts/firmware \
    --listing ../work/phone-facts/firmware-listing.txt --out build/pong/fwpack.bin
cc -I drivers/DitingPower tools/fwpack/test_pack.c -lz -o test_pack && ./test_pack build/pong/fwpack.bin adsp.mbn m3.bin
```

The pack holds firmware bytes. Keep it in local `build/` and never commit it.

## What goes in

| Entry | Source (`vendor/...`) | Raw | Notes |
|---|---|---:|---|
| `adsp.mbn` | `firmware_mnt/image/adsp.mdt` + `adsp.b00..b25` | 20,304,776 | Joined on the host: each `bNN` is placed at its `p_offset`. `b24` has `p_filesz` 0 and no file. The build checks that the mdt equals b00 plus the hash segment b25. `QcomMdt.c` parses the result: 24 load segments, span 0x2800000, which equals pong's `adsp_region` 0x85700000+0x2800000. |
| `slpi.mbn`, `sensors.tar` (only with `--sensors ../work/phone-facts`) | `firmware_mnt/image/slpi.*`; `calibration/sensors/registry`, `pull2/vendor/etc/sensors`, `soc0/` | - | The sensor DSP and the files it reads, for `drivers/PongSensors`. Holds the phone's own calibration: never commit it. |
| `modem.mbn`, `ipa_fws.mbn`, `modem_pr.tar` (only with `--modem`) | `firmware_mnt/image/modem.*`, `ipa_fws.*`, `modem_pr/` | 107 MB, 41 KB, 14 MB | The modem, the packet engine's firmware and the 247 carrier files the modem asks for, for `drivers/PongModem`. |
| `amss.bin`, `amss20.bin`, `m3.bin`, `regdb.bin`, `bdwlan.*` (170), `bdwlang.*` (24) | `firmware_mnt/image/qca6490/` | 22,791,442 | Both amss files are packed because `fwGet` picks one at run time from the TCSR HW major. `Data*.msc` is left out. |
| `hpbtfw20.tlv`, `hpbtfw21.tlv`, `hpnv20*`, `hpnv21*` (102) | `bt_firmware/image/` of the second pull | 997,878 | **Optional** Bluetooth firmware, added with `--bt-src .../phone-facts/pull2 --bt-hashes .../phone-facts/pull2.sha256`. Missing files only print a note; a file that does not match its hash stops the build. Adds about 0.54 MiB to the pack. |
| `voice.cal` | made by `voicepack.py` from `etc/acdbdata/waipio_qrd/QRD_acdb_cal.acdb` of the second pull | 152,896 | **Optional**, with the same two options as Bluetooth. The graphs and calibration of a call for the audio DSP, with the level limit written in (`docs/audio.md`). |
| (GPU) `gmu_gen70000.bin`, `a730_sqe.fw`, `a730_zap.mdt/b01/b02` | `firmware/` | 143,372 | Checked against the listing but **not packed**. `build-pong-ios27-drivers.py` already compiles these files into the kernel, which is in the boot volume. DitingAdreno never read storage, so it is unchanged. |

Every source file must match its size and sha256 in `firmware-listing.txt`, or the build stops.

**Measured result:** 199 entries, 43.1 MB raw, **16,290,077 B (15.54 MiB)** packed.

## Carrier and handoff

- **Where the pack goes.** `fwpack.bin` goes in the boot volume. That volume holds the PONGFAT1 contents (≤128 MiB): about a 94 MB kernel, DarwinBoot, ADT, trust cache, GPU add-on, PongStage and seed. Raw, the firmware would not fit (43 MB), but compressed it does.
- **Why not the RAM root.** Neither driver needs the root, and the root image is already over its 3.5 GiB cap.
- **Loader contract.** This is for the PongStage/DarwinBoot owners. Load `fwpack.bin` into RAM inside the XNU window, in the same static region as the trust cache and RAMDisk. Then publish `/chosen/memory-map/PongFirmware` as 16 bytes, `{u64 pa, u64 bytes}`. `bytes` may be page-rounded, because the pack carries its own total. The kernel never frees this memory, so 15.5 MiB stays resident.
- **Kernel side.** The kernel code is `drivers/DitingPower/PongFwPack.h`. It looks up the range with SecureDT, checks it with `gPhysBase`/`gPhysSize`, maps it with `ml_static_ptovirt`, and inflates one entry into `IOMallocData`.

## Format (little endian)

```
0  "PFW1"  4 u32 count  8 u32 total  12 u32 0
16 count x {char name[32] NUL-padded; u32 offset; u32 packed; u32 raw; u32 0}
then zlib streams. Entries are never empty; raw <= 128 MiB; inflate checks adler32.
```

## Driver changes

- **ADSP (`DitingFirmware.c`).** `sheng_fw_open` tries the pack first, so it no longer waits for the root. If there is no pack, it falls back to `/diting/firmware/adsp.mbn` on the RAM root. The diting UFS PWF2 reader is deleted.
- **Wi-Fi (`fwGet`).** On the `DITING_GUEST_24B156` path, `fwGet` reads the pack and caches the inflated buffers. The UFS reader and its weak import are deleted, and so is the diting-only `regdb_xiaomi.bin` preference.

## Board data and MAC

- **Board data (BDF).** It is still picked at run time from the QMI board ID by the ath11k side: `bdwlan.e<id>`, `bdwlang.*` when `chip_id & 0x10`, and `bdwlan.elf`/`bdwlang.elf` as the fallback. pong's board ID is not in the phone facts, so every variant is packed. That is 11.6 MB raw and about 1.4 MB packed (per-file zlib). Once the ID is known from a boot log, the pack could drop the others.
- **MAC address.** No MAC is packed. The driver picks it at boot, and the owner's address is a boot argument. See `docs/network.md`.
