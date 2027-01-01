# iOS 27 on the Nothing Phone (2)

An unofficial, experimental port of iOS 27.2.1 (24B156) to the Nothing Phone (2) ("pong", Snapdragon 8+ Gen 1 / SM8475, Adreno 730).
iOS runs on the phone itself, from files inside Android's storage. Android stays installed.

**This is research code, not a ready-made ROM.** There is no image to download, and it needs work and your own inputs to build.
Not affiliated with or endorsed by Apple, Nothing, Qualcomm or anyone else named here.

## What works (seen on one phone, 2027-01-01)

| Works | Works partly | Does not work yet |
|---|---|---|
| Calls with sound both ways, Mute, SMS | Call speaker (slow to switch) | Camera |
| Mobile data, Wi-Fi | Smoothness: 120 Hz, but with late frames | AirDrop, NFC, Face ID |
| GPU drawing through Metal, touch, haptics | GPS, compass | Bluetooth sound in calls |
| Sound, voice recorder, Bluetooth music | Sound quality | Passcode, hotspot, 5G |
| Torch, battery, boot menu (Android or iOS) | | Passcode, hotspot, 5G, Apple ID / App Store (wired, untested) |

Apple ID, iCloud, APNs, and App Store support via `UniXNU/AppleAuthStore` (`5dcd67f`) is integrated but not yet tested on the phone — see [docs/authstore.md](docs/authstore.md). Use a spare Apple ID.
The current list with pass tests is in [docs/WORKING-PLAN.md](docs/WORKING-PLAN.md).

## Read this before you try anything

- **Do not rely on it for emergency calls**, and not as your only phone.
- **The speaker driver has no vendor protection** (temperature and excursion). Too high a level can destroy the speaker. See [docs/audio.md](docs/audio.md).
- **The modem's calibration partitions are only ever read.** Keep it that way: writing them can cost you the IMEI for good.
- The values are for this phone. On another phone wrong regulators, GPIOs or memory ranges can damage it.
- Back up first. Everything is at your own risk, without any warranty.

## What is in here

| Folder | Contents |
|---|---|
| `drivers/` | Drivers compiled into the kernel: display, GPU, storage, Wi-Fi, modem, audio, touch, sensors, Bluetooth, video |
| `patches/` | Patches for XNU, Mesa, metal2vulkan and the toolchain |
| `platform-firmware/` | UEFI firmware (Project Mu) for the phone |
| `dts/`, `configs/`, `os-profiles/` | Device tree, kernel configuration, iOS profile |
| `tools/` | Boot menu, storage installer, app installer, GPS, Metal plug-in patch |
| `scripts/`, `tests/` | Build scripts and tests |
| `docs/` | Notes per part: GPU, audio, network, hardware |

## Building

It was built on Linux (Ubuntu in WSL). There is no one-command build. Start with `scripts/build-pong-ios27.py`, [PORTING-PONG.md](PORTING-PONG.md)
(the early porting notes, partly out of date) and the READMEs in the folders. Some paths expect the work to be in `~/hakios`.

You have to bring these yourself; they are **not** included and must not be committed:
- Apple's iOS 27.2.1 restore files, from Apple
- the firmware and calibration files of your own phone (`proprietary-files.txt`)
- the open source trees that the patches are for, at the revisions in `unixnu.lock` and `feeds.toml`

## Porting it to another phone

The SM8475 parts (`drivers/Diting*`, `drivers/PongModem`, `drivers/PongVideo`) are the easiest to reuse. Board values are in `board.toml`, `dts/` and `configs/`.

## Licences and credits

There is no single licence. Each file keeps its own: see its SPDX line, the `LICENSE` files in the folders and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
Files without one are under [LICENSE](LICENSE) (BSD-2-Clause-Patent), except patches, which follow the licence of the code they change.
Some parts are GPL-2.0, GPL-3.0 or APSL-2.0; keep that in mind when you reuse them.

This port stands on the work of UniXNU, UniXNU-diting, HakiOS and many other ports, all named in the notices. Much of the code here was written with Claude Code.
