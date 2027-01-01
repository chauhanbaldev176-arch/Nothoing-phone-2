# Video chip (Iris VPU 2)
H.264 and HEVC decoding by the phone's own video chip, for every app through VideoToolbox. **Not yet run on the phone.**

- `iris/`: UniXNU/QcomIris 3944d59, GPL-2.0-only (transport files BSD-2-Clause-Patent). One change: `vpu2` skips VPU 3's hardware power-off registers.
- `linux/`: four files of Linux v7.3.3 (d50d994bffa3), GPL-2.0-only.
- `smmu4k/`: UniXNU/ArmSmmu4K caa70b0, MIT, under its own symbol names (`PongVideoSmmu.h`).
- `PongVideo27.cpp`, `Marble*`: from UniXNU_marble 5b99cfb (SM7475, same VPU, clock controller, interrupt and stream IDs), adapted.

A kernel containing this folder is GPL-2.0-only code combined with Apple's APSL code: for this phone only, do not distribute builds.
It starts only when `vpu20_4v.mbn` is in the firmware pack; `pong_video=0` turns it off. `video` on the USB console shows its state.
The chip is powered only while something plays.
