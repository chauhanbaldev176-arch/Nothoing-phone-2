# PongBluetooth: the Bluetooth half of the QCA6490 on Nothing Phone (2)

**Status: run once on the phone** (2026-12-25, `pong_bt=2`): engine, clock and sending worked, the loopback failed because reading
had begun on an unconnected pin (inferred). Changed since, not run again. Off by default. The protocol is tested on a PC against
a fake chip; the chip itself has not been reached yet.

| Boot-arg | Default | Effect |
|---|---|---|
| `pong_bt` | 0 | 0: nothing is touched. 1: power up, read version and board id, power down. 2: also load the firmware, reset HCI, set the address, power down. 3: keep it up and hand it to bluetoothd, with the text fixups below. One at a time, from 1. |
| `pong_bt_baud` | 3000000 | `115200` keeps the slow line (loading then takes about 20 s) |
| `pong_bt_coex161` | 0 | 1: clear bit 17 of NVM tag 161 (see "Open questions") |
| `pong_bt_trace` | 0 | log the first N packets each way; later `sysctl kern.hakios.bt_trace=N` |
| `pong_bt_quirks` | `BT_Q_DEFAULT` | what is answered or changed for bluetoothd (`bt_hci.h`) |

USB console: `bluetooth` gives the serial engine's registers as found, after the loopback and after the chip (`BT_UART`), the state, the step reached, why it stopped, the file segment, the last HCI failure and counters;
`bluetooth log` gives the bring-up's own lines, which the system log has lost by the time you can ask. Neither prints an
address or a device name. (`pong_bt_trace` does log raw packets, addresses included: never share that log.)

`sysctl kern.hakios.bt_state`: 1 coming up, 2 bluetoothd's, 3 checked and powered off, -1 failed. The log prefix is `PongBluetooth:`.

## Files

- `PongBluetooth27.cpp`: supplies, pins, clocks, the UART, the address, the `bluetooth` service.
- `PongBtChip.h`: H4 receive and the bring-up as plain C over function pointers.
- `PongBtQca.h`: TLV/NVM files, Qualcomm's commands and answers, file names.
- `PongBtHost.c`, `bt_hci.h`, `bt_queue.h`: the bluetoothd side.
- `tests/run.sh [firmware files]`: host tests under ASan and UBSan.

## Bring-up

With `pong_bt=3` the kernel control and the `bluetooth` service are made first, then the driver waits for the Wi-Fi (see below).

1. Clocks for QUP wrapper 2, engine 5 (0x894000), then the UART's own loopback, all before the chip has power.
   A failed loopback is reported and does not stop the bring-up.
2. Supplies, `BT_EN` (gpio81) low, high, with the crystal latch (gpio204) held over the edge.
3. Version at 115200, then 3 Mbaud with RFR/CTS flow control. A chip that does not follow is restarted at 115200.
4. Patch `hpbtfw<rom>.tlv`, then the NVM. The names come from the ROM version, SoC id and board id **the chip reports**:
   `hpnv<rom>[g].<board>`, then `.b<board>`, then `.bin`, which is logged as `FALLBACK`.
5. HCI_Reset, then the address is read back and must match.

Firmware comes from the RAM pack (`tools/fwpack`, `--bt-src` and `--bt-hashes`). Without it Bluetooth stops with a log line
and nothing else changes. A pack built without those two options holds no Bluetooth file: rebuild it before `pong_bt=2` or 3
(`pong_bt=1` needs none).

### Wi-Fi is not affected by design

Both halves share the supplies. This driver votes the same millivolts as `DitingWifi`, never votes one down, and
switches Bluetooth off with `BT_EN` alone. Both power-ups hold one lock (`diting_wcn_power_lock`) because they use
the same crystal latch.

Bluetooth also waits until the Wi-Fi's cold start is over (`diting_wifi_settled`): its firmware runs, it gave up, or it is
off. If the Wi-Fi's worker hangs, Bluetooth never powers up.

### Address

`/chosen mac-address-bluetooth0` if present. Otherwise it is derived from the Wi-Fi's software-assigned address, marked
locally administered, so no vendor prefix is ever claimed. With neither, `pong_bt=2` and 3 stop. The placeholder in the NVM
files (`00:00:00:00:5a:ad`) is refused. The phone's factory address is not read.

It is as stable as the Wi-Fi's: when the root has no UUID and `pong_wifi_mac` is not given, both are random on each boot and
paired devices are lost.

## What iOS 27's bluetoothd expects

**Seen on a phone** (HakiOS on another device: iOS 27.2 build 24B119, identity iPhone12,1):

- an IOService named `marconi-bt` or `bluetooth`, with `local-mac-address`, `transport-encoding` (3 = H4) and `transport-speed`;
- the kernel control `com.apple.uart.sk.bluetooth`, which hands out a Skywalk channel carrying one H4 packet per slot;
- `/dev/btwake`, `/dev/btreset`, `/dev/btpoweroff`;
- the XPC service `com.apple.BlueTool`, which must report that the controller booted (not used here, see below);
- Broadcom vendor commands, answered or translated in `bt_hci.h`.

**Read in 24B156's bluetoothd, not run:**

- the transport comes from that service's `transport-encoding`, whatever the device identity is; 3 leads to the kernel control;
- it is looked up **once per process**. Without the service at that moment bluetoothd takes USB until it restarts, so the
  service is registered before the chip is powered. Boot-arg `bt-transport-override=3` forces H4;
- "boot", "init" and "deepsleep" go to `com.apple.BlueTool`.

### Text fixups (`pong_bt=3` only)

Four places in 24B156's bluetoothd stop it on this phone. The kernel changes them in memory once the page's signature has been
checked, and only where the original bytes match (`/chosen/text-fixups`; the entries are in the OS profile under
`[bluetooth]`). The file on disk stays Apple's, and no binary of ours is signed or trusted. All this is **read, not run**:

| Offset | Without it | With it |
|---|---|---|
| 0x576850 | `vmm-present` makes bluetoothd skip the chip's start, which then counts as failed for any transport but the virtual one | not a virtual machine, for bluetoothd alone |
| 0x51931c, 0x519330 | no chip is known for this device type, so there is no chip object | chip type 20, a Broadcom one: what `bt_hci.h` answers for |
| 0x4dd7c0 | "boot", "init" and "deepsleep" wait for Apple's BlueTool, which cannot start this chip | done at once; the kernel started the chip |

Because no BlueTool script waits for the bring-up any more, connecting to the kernel control does: up to a minute, then `ENXIO`.
After a failed bring-up each attempt takes five seconds, so bluetoothd's retries cannot spin.

`/product/bluetooth-le` = 1 is set too, which bluetoothd asks MobileGestalt for.

**Assumed:** type 20 suits this chip as well as the iPhone 11's type does in HakiOS (20 is what the iPhone SE 2 gets).

**From iOS 16 on the same chip (hakios-mayfly):** the two fixes at the end of `PongBtQca.h`. Whether iOS 27 needs them is unknown.

## Open questions

- Every NVM file for this chip sets bit 17 of tag 161. On a WCN6750, clearing it fixed 5 GHz Wi-Fi joins beside
  Bluetooth. Nobody has tested that on a QCA6490, so the default leaves it alone.
- `smpe2` at 1012 mV is not in the phone's Bluetooth node. It is voted because the Wi-Fi votes it and mayfly had it on.
- The UART is polled (`shortcut:` in `nextByte`), so an idle phone wakes every 5 ms while `pong_bt=3`.
- The kernel control and the `/dev` nodes are open to every process, as in HakiOS, because bluetoothd runs as `mobile`.

## Provenance and licences

- APSL 2.0 (`LICENSE.APSL-2.0`): `PongBluetooth27.cpp`, `PongBtHost.c`, `PongBt.h`, `PongBtQca.h`, `bt_hci.h`, `bt_queue.h` and
  their two tests, from HakiOS and hakios-mayfly.
- MIT (`THIRD-PARTY-NOTICE`): the observations behind the two fixes, from iOSPlus10 through hakios-mayfly.
- BSD-2-Clause-Patent (`LICENSE`): `PongBtChip.h`, `tests/test_pong_bt.c`, `tests/run.sh`.
- No firmware is stored here.
