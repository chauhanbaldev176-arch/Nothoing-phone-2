# PongHaptic

Vibration motor of the Nothing Phone (2): Awinic AW8692x (`awinic,haptic_hv`) at I2C `0x5a` on `i2c@88c000`. **Off by default.**

- `PongAw8692x.h`: chip protocol, waveforms and drive limits. No XNU dependency.
- `PongI2cGpio.h`: bit-banged I2C master. No XNU dependency.
- `PongHaptic27.cpp`: pins, boot-args, worker thread, USB console command.

PM8350B's `qcom,hv-haptics` block is also enabled in the FDT, but it is not used: see `docs/hardware-status.md`.

## Boot-args
- `pong_haptic=1`: release reset, read the chip ID, log it, reset again. Writes nothing to the chip.
- `pong_haptic=2`: configure the chip and accept requests.
- `pong_haptic_f0=N`: the motor's resonance in 0.1 Hz. Android measures it per unit (`/mnt/vendor/persist/.../haptics/f0`). The default is the FDT's 1700. Values more than 7 % away (`f0_cali_percent`) are ignored.

With `pong_haptic=2`, the USB console has `haptic`, `haptic click`, `haptic buzz` and `haptic stop`. Kernel code can call `pong_haptic_play(ms, strength)`.

## Drive limits
| Limit | Source |
|---|---|
| The boost converter stays bypassed, so the motor sees at most the battery voltage (4.5 V) | FDT `aw8692x_bst_vol_default` allows 9000 mV |
| Buzz gain is at most 40/128, which is 1.0 V RMS at a full battery | FDT `aw8692x_cont_lra_vrms` = 1000 |
| A click is 3 motor periods (~18 ms) at unity gain | Android's own click is 10 ms at 9 V |
| A buzz lasts at most 1000 ms, then the motor rests as long as it ran | our choice |
| Repeats are finite in the chip's sequencer, so a buzz ends even if the kernel dies | the infinite-loop code is never written |

Every configuration write is read back. A mismatch, a missing acknowledge, a chip that does not return to standby, or a fault flag (over-current, over-temperature, under-voltage, boost) puts the chip into reset until the next boot.

The waveforms are generated at the motor's resonance. Android's `haptic_ram.bin` is not needed.

## Test
```
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all tests/test_pong_haptic.c && ./a.out
```
A fake chip sits behind a bit-level I2C slave, so the real bus code and the real protocol both run.

## Not proven
Nothing has run on the phone: the exact chip ID, the bus timing, and how the click and buzz feel at battery voltage are unknown. The first test should be `pong_haptic=1`.

**iOS uses this** through its audio server's "Actuator" device (DitingIOAudio2.h). Its haptic server starts only when `AHSFirmwareReadyNotifier` is published too; not seen on the phone yet.
