# PongSensors

Accelerometer, gyroscope, compass, light and proximity of the Nothing Phone (2), read through Qualcomm's sensor hub. The chips (LSM6DSO, MMC56x3x, STK3BCx) sit on a private bus of the SLPI, a DSP separate from the audio DSP, so the hub is the only way to them. **Off by default.**

## Boot-arg `pong_sensors`
| Value | Effect |
|---|---|
| absent, 0 | off |
| 1 | read the SLPI's shared-memory state, change nothing |
| 2 | boot the SLPI, serve its files, stream, log |
| 3 | also publish HID devices to iOS (needs `offline-hid-input=1 offline-hid-home=1`) |

The USB console's `sensors` prints the link's state and the latest values. Do 1, then 2, then 3.

## Firmware
Everything comes from the RAM pack. Build it with `tools/fwpack/fwpack.py build --sensors ../work/phone-facts ...`. That needs, from the phone:
- `/vendor/firmware_mnt/image/slpi.{mdt,b*}` in `firmware/`;
- `/sys/devices/soc0/{hw_platform,platform_subtype,platform_subtype_id,platform_version,soc_id,revision}` in `soc0/` (the hub chooses its board files by them);
- the sensor registry and `/vendor/etc/sensors`, already pulled.

The registry holds this phone's own calibration. Never commit it.

## Files
- `PongSlpi.cpp`: SLPI boot and GLINK. It compiles `DitingPower/DitingAdsp.cpp` a second time with the SLPI's numbers.
- `PongFastRpc.h`: serves the hub its files, read only. A request to write is refused.
- `PongQrtr.h`: QRTR packets, shared with `PongModem`.
- `PongSsc.h`: QMI service 400, protobuf.
- `PongSensorHid.h`: samples to HID reports in Apple's units (g, rad/s, microtesla).
- `PongMotionHid27.h`: one `IOHIDDevice` per sensor, and one for the orientation. iOS's own `AppleUserHIDEventDriver` decodes them.
- `PongSensors27.cpp`: threads, the DSP's 4 MB of memory behind its own SMMU context, the console.

`PongQrtr.h`, `PongSsc.h` and `PongFastRpc.h` are adapted from edge30-port and are under `LICENSE.APSL-2.0`; the rest is under `LICENSE`.

## Tests
```
F="-std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
clang $F tests/test_pong_ssc.c -lm -o ssc && ./ssc
python3 -I tests/make_tar.py t.tar && clang $F tests/test_pong_fastrpc.c -o rpc && ./rpc t.tar
```
A fake hub and a fake DSP drive the same headers the kernel uses, then send corrupted data.

## Not proven
Nothing has run on the phone. Guesses the first run must settle:
- PAS id 12 and crash item 424 come from Linux's `sm8350_slpi_resource`, not from pong's FDT.
- Whether this hub starts with a read-only registry.
- Whether locationd takes rotation from the orientation device on this product identity. Read from iOS 27.2.1's binaries: it opens `{0x20, 0x8a}`, and wants an orientation event with a `{0xff15, 2}` child holding a newer time each time. Its other path computes rotation from the accelerometer itself, and is chosen by a product table.
- The hub protocol comes from another phone (edge30), where the hub runs on the audio DSP.

## Known gaps
- **Light does not reach iOS, so there is no auto-brightness.** No iOS HID event driver has a light parser, so no descriptor can carry it: it needs an event service of its own that sends ambient light events. The value is in the console only.
- Sensors stream from discovery on, whether or not anything reads them, and the link is polled every 5 ms. Both cost battery.
