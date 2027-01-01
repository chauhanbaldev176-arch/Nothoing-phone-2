# Network on pong

Wi-Fi is a QCA6490 (17cb:1103) on PCIe0, driven by Linux 7.0.14 ath11k behind an Apple80211 interface (`en0`).
On the phone the firmware starts, scans and associates; no join has succeeded yet (see "Joins"). Line numbers are in `work/phone-facts/fdt.dts`.

## Board values checked against pong's fdt

`configs/pong-wifi-sm8475.json` is now what `prepare-pong-wifi.py describe()` reads from pong's fdt.
`tests/test_pong_wifi.py` compares the two. `scripts/pong_wifi_inputs.py` turns the profile into
`DitingWifiInputs.h`; before, no iOS 27 build step made that file, so the driver could not compile.

| Item | pong | Change |
| --- | --- | --- |
| PARF, PHY, DBI, iATU | 0x1c00000, 0x1c06000, 0x60000000, 0x60001000 (21160) | same as diting |
| Endpoint memory | 0x60400000, 0x3c00000 (`ranges`; Linux puts BAR0 there) | was 0x60200000, inside pong's config window |
| PHY table, status, power-down, aux clock, latency | `qcom,phy-sequence` and neighbours | same |
| GDSC, collapse vote | 0x17b004 (1121), 0x162128 bit 0 (1115) | same; the property name differs |
| Resets, clocks | GCC 4 and 7; same GCC clock IDs | same; names and frequency property differ |
| MSI | DesignWare MSI on SPI 141 | not in pong's fdt, which only names SPI 140 and the ITS; the value is from sm8450.dtsi |
| SMMU | SID 0x1c01, IOVA 0xa0000000 to 0xb0000000 (21245) | same; the fdt gives no context bank |
| GPIOs | WLAN_EN 80, BT_EN 81, SW_CTRL 82, PERST 94, CLKREQ 95, WAKE 96, XO 204 (28970, 7117, 6113) | same |
| Rails and AOP message | eight rails, `s3e` for the internal PA (28970) | same |
| PCI subsystem ID | unknown | diting's 17cb:0108 was required; it is now only logged |

Two inputs are still diting's: the PMIC type bytes checked by `railReady()` and the Gen2 link target. If a rail
check fails on a type mismatch, the log line `rail ... not ready ... type=` shows what pong reported.

## Board data

pong's cnss node names no board file, and the phone has no Xiaomi `bd_l12*`. The driver asks the chip for its board
ID and loads `bdwlan.eNN`, or `bdwlang.eNN` when `chip_id & 0x10`. For ID 0xff, or an ID without a file, it loads
the generic `bdwlan.elf` or `bdwlang.elf`. The choice is logged as:

    PONG WIFI BOARD ID: board_id=0x.. chip_id=0x.. board file bdwlan....

Keep that line from the first boot. A generic file can mean weak or badly calibrated radio output.

## Joins

First joins on the phone (25 December 2026, two bands, about -55 dBm): iOS hands over a correct WPA2 request, the channel and the
station entry are set up without an error, then eight authentication frames get no answer. The key exchange was never reached.
`wifi` now prints what became of those frames, and the log gets the same line as `wifi: join failed: ...`:

    WIFI_LAST_JOIN step=auth result=2 freq=.. chflags=0x.. heard=.. auth=sent/received assoc=sent/received left=.. status=.. reason=.. ...
    WIFI_PA mv=.. status=0x.. enable=0x..

| What it shows | What it means |
|---|---|
| `noack=8`, `probe_resp=0` after scans | frames are "sent" but nothing answers: the radio's transmit side (supply, board data) |
| `discard=8` | the firmware refused them: channel or station state (`chflags` bit 1 is no-transmit) |
| `ack=8 auth=8/0` | the access point got them; its answer is lost on our receive side |
| `dropped=8`, or no completion at all | they never left the driver, or completions do not arrive |
| `heard=0` | the radio is not on the access point's channel |
| `status` / `reason` not 0 | the access point refused or ended it, with its 802.11 code |

`WIFI_PA` is the internal amplifier's supply (`smpe3`, 2200 mV in pong's cnss node), sampled 400 ms into a join. Bit 7 of `status`
and of `enable` means on. CNSS2 leaves this rail to the chip's power sequencer through the AOP message. On pong it stayed off, and that
was why nothing answered. With our own request the access point authenticated and associated us. So the driver now requests 2200 mV when
the sample after the AOP message shows the rail off. `pong_wifi_pa_vote=0` never requests it, `=1` always does.

After the association the firmware crashed, before the first handshake frame. The cause is not known. `wifi` now prints:

    WIFI_CRASH mhi=4 ee=.. error=../../../.. dump=2 text=...
    WIFI_COMMANDS w5008/28 v0 1f=64 -12; ... hb/40 -5;
    WIFI_EVENTS e6004/24 -9; ...

`text` is the firmware's own message out of its memory dump (`dump=2`: complete). The commands are the last twelve, oldest first: WMI (`w`)
or HTT (`h`) number in hex, size, interface, parameter=value, and milliseconds before the crash. The numbers are in ath11k's `wmi.h`
and `dp.h`. A crash is logged once and ends Wi-Fi until the phone restarts: Linux's own chip restart failed here.

`pong_wifi_simple=1` joins at 20 MHz without VHT; `=2` with 802.11a/g rates only, without HT, WMM and its commands.
The WMM parameter command crashes this phone's firmware, so it is only sent with `pong_wifi_wmm=1`; the firmware's own defaults apply.

The `wifi` commands and the station's log lines no longer contain network names, hardware addresses or keys. ath11k's own warnings can
still name an access point's address, and DHCP lines show local IP addresses: read a log before sharing it.

## MAC address

First match wins:

1. `pong_wifi_mac=aabbccddeeff` (colons allowed) on the kernel command line. Pass it at build time with
   `build-pong-ios27-bootimg.py --kernel-arg pong_wifi_mac=...`. It then sits in that boot image and its report files,
   so do not commit or share them. A malformed, multicast or zero address is logged and ignored.
2. The address the Wi-Fi firmware reports, unless it is Atheros's placeholder block 00:03:7f.
3. `02:` plus the last ten digits of the root UUID in `/chosen/root-matching`. The UUID comes from the OS profile, so
   two phones booting the same image get the same address. Use option 1 if both are on one network.
4. A random locally administered address, fixed for that boot. This is new; Wi-Fi used to stop when no UUID was there.

## Clock

Every run started in 1970, so no website certificate was valid yet: `drivers/ArmDTPlatform`, which reads `boot-epoch`, is not
compiled for iOS 27. `DitingButtons27.cpp` now sets the calendar before launchd starts:

- To the time the boot image was made (`boot-epoch`), always. Until iOS has asked a time server the clock is that much behind.
- To the right time, with `build-pong-ios27-bootimg.py --rtc-offset N`: the PMIC counts seconds while the phone is off, and N is
  what Android adds to them. Read it once in Android (nothing is written):

      adb shell su -c 'echo $(( $(date +%s) - $(cat /sys/class/rtc/rtc0/since_epoch) ))'

  Read it again after the battery was empty. A result before `boot-epoch` or ten years after it is not used.

The log says `PongClock: calendar starts at ...`. Registers from HackiOS-venus-darwin (`drivers/board/rtc.c`, APSL-2.0, only read).

## From scan to Safari

Fixed in this repo:

- A scan request arriving just after a join replaced the join, because the station code has one request slot. `wifid`
  then waited for ever. Such a scan is now answered from the cache.
- A beacon miss during a join ended it without telling `wifid`. It now gets a failed result.
- When the firmware dies during a join, iOS 27 now gets its 540-byte event instead of an empty one.
- Leaving a network while its join waited for a scan did not cancel the join.
- Saved networks were never joined by themselves: `wifid` asks for signal bounds (request 106), got "not supported" and then
  found every network too weak. Now -100 to 0 dBm with a threshold of -85 (from unixnu-elden, same iOS build). Look for
  `Device RSSI bounds` in `wifid`'s log.
- `wifid`, Settings and `locationd` shared one place in the scan list and took results from each other.
- Status messages that iOS only sends (heartbeat, external power, ...) are accepted instead of refused.
- A join with a passphrase was refused when its auth type was not one of the known values. It now goes on: the station
  code reads the network's own security element and always uses WPA2-Personal. Without a passphrase it is still refused.

Works as designed, checked by reading only: DHCP and DNS are done by iOS over `en0`, and 6 GHz is left out of scans and
of the channel list, so 6 GHz networks do not appear.

Known limits:

- WPA2-Personal (AES) and open networks only. SAE and protected management frames are missing, so WPA3-only networks
  and WPA2 networks that require protected frames are refused. A WPA2/WPA3 mixed network should join as WPA2.
- No roaming between access points, no 802.1X.
- A scan that a join overwrites before the worker sees it gets no completion event. The window is a few milliseconds.
- Apple80211 requests 106 (RSSI bounds) and 207 (channel info) return "not supported". Their layouts have to be read
  from `wifid` and the IO80211 family in the IPSW, which is on hold. The same goes for checking the 540-byte event.

## USB as a first debugging link

The kernel has a USB serial console (CDC ACM). It has **no** USB network function: no NCM, RNDIS or ECM. The optional
usbmux channel (`diting_usb_mux=1`) would forward TCP ports to `lockdownd`, but needs a daemon and a launchd job in the
root image that this repo's RAM root does not have, so treat it as unavailable.

Use the console for logs and Wi-Fi bring-up. `diting_usb=1` is already in `board.toml`. If the console never appears,
add `--kernel-arg diting_usb_force=1`, which skips the wait for the ADSP to report a cable. The kernel arguments may total
1000 bytes and `board.toml` already uses 940.

    lsusb -d 05ac:1881
    python3 scripts/capture-pong-usb-console.py --seconds 60 --output /tmp/pong-console.log
    python3 scripts/pong-usb-command.py status
    python3 scripts/pong-usb-command.py wifi
    python3 scripts/pong-usb-command.py wifi scan
    python3 scripts/pong-usb-command.py wifi join MySSID MyPassword

On WSL, attach the device from Windows first (`usbipd list`, `usbipd bind --busid X`, `usbipd attach --wsl --busid X`).
If `/dev/ttyACM0` is missing because the WSL kernel has no `cdc_acm`, use `scripts/pong-usb-libusb.py`. A join command
is limited to 63 characters, and the SSID cannot contain spaces.

Changed for pong: the repeater tuning is now pong's (14580: 0x40, 0x22, 0x64), and the host tools find 05ac:1881. The
I2C bus (0x994000, 14501), address 0x4f, GPIO 206/207, reset GPIO (PM8350C 7), supplies and SMMU SID 0 match pong's fdt.
The kernel allocates its own USB DMA memory, so no loader handoff is needed. pong also has a redriver at 0x1c
(14545), which the driver does not program; it should only matter for SuperSpeed, and the console is High-Speed.

## Cellular

On the phone the modem registers and iOS uses its data session as `en1`: `drivers/PongModem`, boot-arg `pong_modem` 1 to 7, off by default. The
stages, the rules for the IMEI and the radio calibration, and what is proven are in `drivers/PongModem/README.md`. UniXNU_marble
(SM7475, same modem and IPA addresses as pong) and unixnu-xigua (SM8550) report mobile data working on iOS 27 this way.

Not there: the sound of calls and `pdp_ip0`; carrier name, signal bars, SMS (`pong_cell_sms`) and call signalling (`pong_cell_voice`, silent calls) are built (`pong_cell_ui=1`, drivers/PongModem/README.md) but not tried, IPv6, data while roaming.

Until then use Wi-Fi.
