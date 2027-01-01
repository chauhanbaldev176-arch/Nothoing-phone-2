# pong hardware status

Every device in pong's live FDT that iOS could use. Sources: `work/phone-facts/` (`fdt.dts`, `runtime2.txt`, `lsmod.txt`, `dmesg.txt`, `pull2/`, `calibration/`). None of these drivers has run on a pong yet.

State: **driver** = source in this repo; **desc** = device tree or notes only; **none** = nothing. Effort: S = days, M = a couple of weeks, L = a month or more, X = not realistic.

## Sensors and feedback

| Device | Bus / address | Chip | State here | Prior art | Effort |
|---|---|---|---|---|---|
| Haptics (the motor) | I2C 0x88c000 (QUP2 SE18, gpio68/69) 0x5a, reset gpio99, irq gpio51 | Awinic AW8692x (exact ID not captured) | driver: `drivers/PongHaptic`, off by default | hakios-xnu-kernel `haptic.c`, Linux `aw86927.c`, NothingOSS `haptic_hv` | S (kernel); M (iOS "Actuator" audio device) |
| Haptics (unused) | SPMI 0, SID 3 (PM8350B), 0xf000 | `qcom,hv-haptics` | none, on purpose: see below | NothingOSS `qcom-hv-haptics.c` | - |
| Accelerometer, gyroscope | SLPI private bus | ST LSM6DSO | driver: `drivers/PongSensors`, off by default, never run on the phone | edge30 `ssc.c`, `fastrpc.c`, `sensor_axes_core.h` | L |
| Compass | SLPI private bus | Memsic MMC56x3x | same | same | with the above |
| Light, colour, proximity (front) | SLPI private bus | Sensortek STK3BCx | same | same | with the above |
| Light, colour (back) | SLPI private bus | Sensortek STK3B6x | none | same | iOS has no use for it |
| SAR (grip) | SLPI private bus | Awinic AW9610x | none | - | only for modem power |
| Barometer | - | none: `lps22hh` is only an unused registry template | - | - | not fitted |
| Hall (flip cover) | - | `bu52053nvx` is only a registry template; not in the live sensor list | - | - | not fitted |
| Under-display fingerprint | platform node, irq gpio40, reset gpio41 | Goodix | desc, disabled | none; matching runs in Android's TrustZone app | X (Apple's SEP is required) |
| Glyph LEDs | I2C 0x994000 (QUP0 SE5, gpio206/207) 0x3a, reset gpio44, irq gpio60 | Awinic AW20036, imax index 1, max 0xff | none | NothingOSS `leds-aw20036.c` | S (kernel); no iOS client exists |
| Notification LED | SPMI SID 2 (PM8350C) 0xe800, red/green/blue | LPG PWM | none | Linux `leds-qcom-lpg.c` | S; no iOS client |

**Which haptic part drives the motor.** The Awinic one. `haptic_hv` binds only after its chip-ID read succeeds, it owns the `aw_vibrator` LED node, and Android keeps a measured motor resonance for it (`calibration/haptics/f0`). `qcom,hv-haptics` also binds, but a block inside the PMIC always does, and its node holds Qualcomm's reference-board defaults.

**The sensor hub is not on the ADSP.** On SM8475 the sensor core is a separate DSP: `remoteproc-slpi@02400000` (`slpi.mdt`, memory 0x88000000, GLINK remote-pid 3, IPCC client 4, QRTR net-id 2, FastRPC label `sdsp`, SMMU stream 0x541), and `qcom,msm-ssc-sensors` points at it. `DitingPower`'s ADSP transport cannot reach it as it is.

## Audio

| Device | Bus / address | Chip | State here | Prior art | Effort |
|---|---|---|---|---|---|
| Speakers (2) | I2C 0xa94000 (QUP1 SE13, gpio48/49) 0x34/0x35, reset gpio1/89, tertiary MI2S gpio121-124 | NXP TFA9873 N1B | driver: `DitingPower/DitingAudio.cpp`, `pong_audio=3`, off by default, level limited, not yet run on the phone (`docs/audio.md`) | the same file; UniXNU pong pages report iPadOS 18 playback | L |
| Microphones, headset codec | LPASS SoundWire | WCD9380 family | bottom microphone: `PongAudio/PongMic.h`, `pong_audio=7`, off by default, not yet run on the phone (`docs/audio.md`); calls: earpiece and microphone, with `pong_cell_voice=1`, not yet run; headset: none | edge30 `mic.c` (other wiring) | L |
| USB-C analogue audio switch | I2C 0x994000 0x42 | FSA4480 | none | Linux `fsa4480.c` | S, useless before the codec works |

## Power, charging, thermal

| Device | Bus / address | Chip | State here | Prior art | Effort |
|---|---|---|---|---|---|
| Battery gauge and charger | ADSP `pmic_glink`, `charger_pd` | Qualcomm battmgr | driver: `DitingPower/DitingBattery.cpp` | same | S to confirm |
| Wireless charging | behind battmgr | IDT P9415 | reported by battmgr | - | nothing needed |
| SoC temperature | TSENS 0xc263000, 0xc265000 | tsens v2 | none | Linux `qcom/tsens` | S |
| Board temperature | SPMI ADC5 (PMK8350) | PMIC ADC + NTCs | none | Linux `qcom-spmi-adc5` | M |

## USB, radio, camera, light

| Device | Bus / address | Chip | State here | Prior art | Effort |
|---|---|---|---|---|---|
| USB-C data | DWC3 (`configs/pong-usb-sm8475.json`) | Synopsys + QMP/SNPS PHY | driver: `drivers/DitingUsb` | same | S to confirm |
| USB-C roles / PD | ADSP `pmic_glink` UCSI | Qualcomm UCSI | driver: `DitingPower/DitingUcsi.c` | same | S to confirm |
| eUSB2 repeater | I2C 0x994000 0x4f, reset PMIC gpio7 | NXP eUSB2 | none (relies on the bootloader's state) | Linux `phy-nxp-ptn3222.c` | S |
| SuperSpeed redriver | I2C 0x994000 0x1c | ON Semi | none | `ssusb-redriver` | S, only for USB 3 / DisplayPort |
| NFC | I2C 0xa84000 (QUP1 SE9) 0x28, irq gpio46, ven gpio34, firm gpio45, clkreq gpio35 | NXP SN-series | none | Linux `nxp-nci` | X (iOS wants Apple's controller and secure element) |
| Rear main camera | CCI, slave 0x20 | Sony IMX890 | none | edge30 `camera.c` (other sensors) | L |
| Other cameras | CCI: 3 `cam-sensor` nodes in total, 2 actuators | not captured | none | same | L |
| Flash / torch | SPMI SID 2 (PM8350C) 0xee00, 4 channels | `qti-pm8350c-flash-led` | none | Linux `leds-qcom-flash.c` | S |
| Buttons | PMK8350 PON, PM8350 gpio6 | - | driver: `NativeHid27/DitingButtons27.cpp` | same | S to confirm |

## Still to pull from the phone (read-only)
- SLPI firmware: `/vendor/firmware_mnt/image/slpi.{mdt,b00..b23}`, `slpir.jsn`, `slpius.jsn` (listed, not pulled).
- `/sys/devices/soc0/{soc_id,hw_platform,platform_subtype,platform_subtype_id,platform_version,revision}`: the hub picks its config files by these.
- Speaker protection module: `find /vendor -name 'libtfadsp*'` (usually `/vendor/lib/rfsa/adsp/`).
- The boot-time `haptic_hv` / `aw8692x` dmesg lines (chip ID), right after an Android reboot.
- `dmesg | grep -i 'probe success'` right after a reboot (camera sensor models).
