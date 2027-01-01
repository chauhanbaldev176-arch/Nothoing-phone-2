# PongTouch

Goodix Berlin-D (`goodix,brl-d`, GT9916-class) SPI touch driver for the Nothing Phone (2) "pong" (SM8475) on iOS 27.2.1 (24B156). It follows the structure of UniXNU `drivers/DitingTouch`. It is the producer for the unchanged `NativeHidInput27.cpp` ABI: the `native_touch_*` seqlock plus `native_touch_set_sink`, contacts on a 0..65535 axis, up to 10 fingers. It replaces `DitingTouch27.cpp` in the build, because both define those symbols.

## Files
- `PongBrlProtocol.h`: the wire protocol with no XNU or Linux dependencies. It covers framing, checksums, fw_version/ic_info parsing, start/wake, event parsing, polling and sleep.
- `PongTouch27.cpp`: the XNU side. It does the RPMh supply votes, the GCC QUP0/SE4 votes, the GENI FIFO transport (`DitingGeniSpi.h`, copied verbatim), the GPIO bit-bang fallback, the polling worker and the publish step.
- `tests/test_pong_brl.c`: a host test against a fake chip that uses the real SPI framing.

## Hardware (from the pong live FDT and phone-facts)
- SPI: QUP0 SE4 `0x990000`, mode 0. gpio16-19 (MISO/MOSI/CLK/CS, func `qup4`), with the CS driven as a GPIO around each transaction. GENI runs at 4 MHz. If the TZ has disabled the FIFO (`GENI_IF_DISABLE_RO`, which mayfly found on the same SE), the driver bit-bangs instead (`touch_bitbang_ticks`, default 4). If bit-bang cannot talk to the chip, it retries once with MISO and MOSI swapped, because the pinctrl names disagree with the SE pin convention.
- Reset is gpio20 (active low) and INT is gpio21 (active low, pulled up). The INT level is polled every 4 ms, with a forced poll every 10 cycles. No interrupt controller is used.
- IOVDD is `ldoc12` (pm8350c_l12) at 1.8 V and AVDD is `ldoc3` (pm8350c_l3) at 2.7 V (DT init voltage), both in HPM. The order is IOVDD, 3 ms, AVDD, 15 ms, as in Nothing's `brl_power_on()`.
- Panel axes are 1080x2412 (`goodix,panel-max-x/y`). Raw pixels are scaled to 0..65535. `pong_touch_flip=1|2|3` mirrors X, Y or both.

## Protocol (mainline goodix_berlin_{core,spi}.c and NothingOSS sm8475 goodix_brl_{hw,spi}.c)
- Read: `F1 + BE32 addr + FF FF FF` (3 dummy bytes on brl-d) followed by the data. Write: `F0 + BE32 addr + data`.
- Start and wake: reset 2 ms low, 4 ms wait, 8x`AA` echoed at 0x10000 (device confirm), 100 ms wait, then fw_version at 0x10014 (28 bytes, checksummed) and ic_info at 0x10070 (length-prefixed, checksummed). From ic_info it takes `cmd_addr` (misc+0), `touch_data_addr` (misc+44), and the head/point lengths, which must both be 8.
- Event: one read of 90 bytes from `touch_data_addr` (8-byte header, 10x8-byte points, checksum). Bit 7 of status is touch, `[2]&0xf` is the count, a point is `id<<4|type, -, x16, y16, w16`, and types 1 and 3 (stylus) are skipped. Each frame is a full snapshot, so a missing slot means the finger lifted. When bit 6 is set with request code 3, the driver resets the chip. The status byte is cleared after every non-idle frame.
- Sleep: `00 00 04 84 88 00` is written to `cmd_addr` (Nothing `brl_suspend`, DT `goodix,sleep-enable`). Wake is a full start.

## Entry points
`pong_touch27_start()` is on by default; `pong_touch=0` turns it off. The others are `pong_touch_set_display(bool on)`, which the display power path should call, `pong_touch_request_release()`, and `pong_touch_usb_command("hid status|release|reset|sleep|wake")`. The build must add the include directory that holds `DitingPlatformResources.h`, `DitingGccVotes.h` and `QcomRpmh.h`. Those provide `diting_rpmh_*`, `diting_gcc_*`, `qcom_cmd_db_find` and `diting_power_note_touch`.

## Verified
`clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all tests/test_pong_brl.c && ./a.out` passes. It covers frame bytes, checksums, ic_info and version parsing, 1/2/3/10-finger frames, move/lift, stylus skip, corrupt header/data/count, the reset request, axis clamping and flip, and start/poll/sleep against the fake chip. `PongTouch27.cpp` was only syntax-checked against stub XNU headers.

## Untested on hardware (all of it)
- That GENI on SE4 works or falls back correctly, and that bit-bang at 4 ticks meets the Berlin-D timing.
- Which of gpio16 and gpio17 is MISO.
- The RPMh votes and the 2.7 V AVDD. The Android bootloader or kernel may leave a different voltage set.
- Whether the firmware left by Android (gesture or pocket mode) recovers after the reset pulse alone.
- The misc offsets 44 to 54, which come from the NothingOSS struct and match mainline for `touch_data_addr`.
- Coordinate orientation on the real panel (use `pong_touch_flip` if it is wrong).
- Sleep and wake with the real display path, which must call `pong_touch_set_display`.

## Not implemented
- Firmware/config upload (`goodix_firmware.bin` and `goodix_cfg_group.bin` are not used; the driver relies on the firmware already in flash).
- Gestures, FOD and stylus.
- Charger-mode and ESD-tick commands.
- Stale-contact timers: frames are full snapshots, so the next valid frame corrects any stuck contact.
- HID tap/swipe injection.
