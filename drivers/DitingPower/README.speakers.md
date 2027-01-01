# Speakers: limited, because the vendor's protection does not run

The TFA9873 N1B has no DSP. Its temperature and excursion limits run on the ADSP, in NXP modules Android loads into the audio graph (`libtfadsp_rx.so` for output, `libtfadsp_tx.so` for current and voltage feedback). The graph built here has neither. So `DitingAudio.cpp` cuts every sample to -9 dB (raised from -18 dB at the user's request, 2026-12-26) and keeps the amplifiers' boost converter off (`PongAudio/PongTfa.h`).

## Before raising the limit further
1. Pull `libtfadsp_rx.so` and `libtfadsp_tx.so` (`/vendor/lib/rfsa/adsp`).
2. Serve them to the ADSP over FastRPC, as `PongSensors/PongFastRpc.h` does for the SLPI.
3. Put both modules in the graph, with the feedback path running.
4. Send the amplifier container's parameters and this unit's coil calibration, and read them back.
5. Mute if any step fails or feedback stops.

Never commit the modules, the container or the calibration.
