# Sound

## Stage 1: a silent speaker (`pong_audio=1`, off by default)
`drivers/PongAudio` publishes a built-in stereo device "Speaker" (48 kHz, 16 bit) with a 16-step volume and a mute. It keeps time and plays into nothing: no ADSP, no I2C, no amplifier. It reuses the IOAudio2 adapter in `drivers/DitingPower/DitingIOAudio2.h`.

- Apple's IOAudio2Family is already in the joined kernel, so our classes have other names and `PongAudio2Device` names Apple's `IOAudio2Device` as its parent metaclass. CoreAudio looks for that class.
- `pong_audio=2` adds "Hawking", a silent input. HakiOS found that VirtualAudio builds the speaker route only with it; 27.2.1's VirtualAudio still contains that device. Try it if 1 gives a device but no volume display.
- Checked against 27.2.1's files: the user-client method numbers and sizes, the 40-byte clock page, the property names, and that CoreAudio matches by class name. Not run on the phone.
- CoreAudio on iOS 18 assumed a 24 MHz host clock; this phone's runs at 19.2 MHz. If audio time drifts or apps report overloads, look there first.

## Stage 2: the real speaker (`pong_audio=3`), not yet run on the phone
`drivers/DitingPower/DitingAudio.cpp` (UniXNU-diting) opens the ADSP's `adsp_apps` channel, builds a playback graph to the tertiary MI2S port and drives the two TFA9873 amplifiers. The device is published at once; until the hardware is ready, and after any failure, it behaves as in stage 1. It needs `diting_adsp=2` and `tfa98xx.cnt` in the firmware pack: put the phone's `/vendor/firmware/tfa98xx.cnt` into `work/phone-facts/firmware/vendor/firmware/` and rebuild the pack.

**No vendor protection.** Android's temperature and excursion limits run on the ADSP (`libtfadsp_rx.so`), which is not loaded. Instead every sample is cut to -9 dB after the volume (-18 dB until 2026-12-26; raised at the user's request), and the amplifiers' boost converter is off, as in the vendor's own receiver profile. Do not raise the level or switch the boost on before the steps in `drivers/DitingPower/README.speakers.md` are done.

Board values, all from pong's own files:

| Value | Source |
|---|---|
| I2C `a94000`, gpio48/49 `qup13`, addresses 0x34/0x35 | device tree |
| Reset gpio 1 and 89, high = reset | device tree; default polarity in the code of `tfa98xx_dlkm.ko` |
| Start-up registers for revisions 0b73 and 1a73 | code of `tfa98xx_dlkm.ko` |
| Amplifier settings | `tfa98xx.cnt`, profile `speaker` |
| Tertiary MI2S, 48 kHz, 2 x 32 bit, playback on SD1, gpio121-124 | device tree, `resourcemanager_waipio_qrd.xml` |
| SMMU stream 0x1801, addresses from 0x10000000 | device tree (`qcom,msm-audio-ion`) |

`audio` on the USB console shows the step, the last error and the counters. Steps: 1 ADSP, 2 container, 3 bus, 4 amplifiers, 5 DSP memory, 6 graph, 7 ready, 8/9 start of a stream, 10 stopped for good, 11/12 buffers.

## Stage 3: the bottom microphone (`pong_audio=7`), not yet run on the phone
Option 7 is option 3 plus one microphone, mono, 48 kHz: AMIC1 -> WCD938x ADC1 -> SoundWire -> TX macro decimator 0 -> ADSP -> the input device "Hawking". Bias, codec and clocks are on only between iOS's StartIO and StopIO; otherwise the codec is held in reset. A failure leaves the input silent and the speaker as it is; after three failures the microphone stays off until the next restart. It needs the speaker's DSP start to have succeeded. The first 0.3 s of the bias are muted.

The order comes from UniXNU_marble (SM7475, same codec and SoundWire master). Checked against pong's own files:

| Value | Source |
|---|---|
| Codec reset gpio43, low = reset; SoundWire pins LPI 0, 1, 2, 14 | device tree |
| TX slave port 1, channel 1 -> master port 2, lane 1; 9.6 MHz bus | device tree, `swr_ctrl_dlkm.ko` |
| Macro clocks, SoundWire v1.7 set-up, decimator input 5 (SWR_MIC4) | code of `va_macro`, `tx_macro` and `swr_ctrl` modules |
| Codec start-up, bias 2.75 V, ADC1 gain 14 | code of `wcd938x_dlkm.ko`, vendor mixer paths |

`audio` on the USB console prints a `MIC` line: state (0 off, 1 on, 2 failed), the last step, the error and counters. No samples or levels are logged. Not checked: the BOB rail that feeds the bias is voted on without a voltage, so it is assumed to be at 3.0 V or more.

## Stage 4: calls (`pong_audio=7` with `pong_cell_voice=1`), not yet run on the phone
The modem and the audio DSP exchange the speech directly; the CPU only opens the two graphs, and nothing of a call is stored or logged. For a call the speaker's graph is closed (iOS then plays into silence), the upper amplifier (0x34) gets the vendor's `receiver` profile and the lower one stays off. The microphone comes on only for a connected call, muted for the first 0.3 s. When the modem driver ends the call, or no longer confirms it, everything is closed and the speaker comes back.

It needs `voice.cal` in the firmware pack: `tools/fwpack/fwpack.py build ... --bt-src ../work/phone-facts/pull2 --bt-hashes ../work/phone-facts/pull2.sha256` makes it from the phone's `QRD_acdb_cal.acdb`.

**Level.** The CPU never sees the samples, so the limit is a gain of -3 dB in the DSP: module 0x41da, the last gain module of the downlink. `voicepack.py` writes it into every calibration row the DSP can choose, the driver sets it again, and the earpiece amplifier is switched on only after the DSP itself reports the module on and at that gain or less. This is asked again each second; another answer ends the sound of the call.

| Value | Source |
|---|---|
| Downlink graph: voice, handset; subgraphs b000002a, 45, 44, 41, 40 | ACDB, graph keys |
| Uplink graph: handset, one microphone; subgraphs b000003f, 3e, 39 | ACDB, graph keys; its converters are set to one channel |
| All modules of both graphs are in the DSP image, none is loaded at run time | `adsp.b18`; the ACDB's list of loadable modules |
| Tertiary MI2S, SD1, 48 kHz, 2 x 32 bit; codec DMA mono 16 bit | ACDB, device calibration |
| Earpiece = amplifier 0x34, profile `receiver` | `mixer_paths_waipio_qrd.xml`, code of `tfa98xx_dlkm.ko`, `tfa98xx.cnt` |

`audio` prints a `CALL` line: the last step, counts, whether the microphone is open, and the gain the DSP reported. Not there yet: speakerphone, iOS's call volume, mute from iOS, an own ringing tone when the network sends none, Bluetooth, calls on 2G/3G.

## Earpiece, loudspeaker and recording microphone (`pong_audio=7`), not yet run on the phone
iOS 27 knows its sound devices by name. Beside "Speaker" and the silent "Hawking" there are now "Receiver" (port type `prec`, one channel, volume only) and "HPMic" (port type `pmbi`, data sources `imic` and `smic`): names, port types and controls follow breezeczz/NativeIOA2Audio b96ef3d (BSD-2-Clause-Patent). Without "Receiver" iOS has no earpiece to choose, so its loudspeaker button in calls stays off; it never records from "Hawking".

A call starts on the earpiece. iOS starting "Speaker" during the call, both volume buttons pressed together, or `audio loud` on the console switches the lower amplifier on as well; "Receiver", the buttons again, or `audio ear` switch it off. It plays the same limited stream (-9 dB in the DSP). Unproven: that iOS starts one of the two devices when its button is tapped. Outside calls, sound for the earpiece plays on both speakers.
