# PongModem

Mobile data on the Nothing Phone (2): starts the modem, gives it its files, takes it online and shows the data session as `en1`.
**Off by default. Tested on the PC only; nothing here has run on the phone.**

## Boot-arg `pong_modem`
Each value does all before it. Go up one at a time.

| Value | Effect | Runs |
|---|---|---|
| absent, 0 | off | |
| 1 | check shared memory, rails, TrustZone and the firmware pack; change nothing | once |
| 2 | start the modem, list the services it announces | 60 s |
| 3 | give it the service locator and its carrier files (read only, from the RAM pack) | 60 s |
| 4 | bring up the IPA, the engine that moves its packets; if that fails, 4 to 6 go on without it | 60 s |
| 5 | **read the EFS into RAM** and serve it from there; radio offline | 60 s |
| 6 | SIM, radio online, network registration | 3 min |
| 7 | data session, `en1` with address, route and DNS by DHCP | until it crashes or `modem stop` |

`pong_apn=NAME` sets the access point; without it the network and the SIM's profile decide. USB console: `modem` (state), `modem stop`,
`modem apn NAME` (`modem apn` alone: automatic again). There is no data while roaming.

`pong_cell_metered=1` marks `en1` expensive and constrained (Low Data Mode), so that iOS keeps its own downloads back; without the marks it
is then not used. Off by default. `pong_cell_mb=N` takes `en1` down after N million bytes, both ways together, until a restart (0 or
absent: no limit). Its type stays wired: as cellular, iOS would ask CommCenter's rules for every app, and nothing answers there.

## `pong_cell_ui=1`: carrier name and signal in iOS (not tried on the phone yet)
Off by default. With `pong_modem` at 6 or 7, `sdx70/` shows CommCenter an Apple baseband (Mav25) and passes its QMI to the modem, so that
iOS itself asks for name, signal and registration. `build-pong-ios27-bootimg.py` adds the device tree's `baseband` node with the option.
- Data stays on `en1`; a session that iOS starts is refused, and `pdp_ip0`..`3` carry nothing.
- Every call and USSD request of iOS is refused, emergency calls too, unless `pong_cell_voice=1`: see "Calls".
- `pong_cell_sms=1`: iOS receives SMS through its own path (QMI WMS), and every sending is refused. `=2`: it sends too, **also the activation
  SMS** of iMessage and FaceTime, which costs money and gives the number to Apple; both look alike here (`REG-REQ` in the text is only a habit
  of iOS), so switch both off in Settings first. 0 or absent: no SMS. `modem` counts `received`, `sent` (asked, not delivered) and `kept back`.
- `cs=1` in `modem`: the network attached the phone for circuit-switched services too, which carries SMS without IMS. `cs=0` on a 4G or 5G
  network: SMS needs IMS, which `pong_cell_sms` and `pong_cell_voice` both bring up at `pong_modem=7`.
- Airplane mode is iOS's: while it has the radio off, this driver does not switch it on again.
- iOS then reads the phone's own IMEI from the modem, as on any iPhone. The device tree has none. The chip serial number that iOS sees is a
  constant of the bridge.
- CommCenter wants the baseband files in Preboot, which is `/private/var/ngpu/preboot` in Data: the content of iOS's own
  `/usr/standalone/update/Mav25.Release.bbfw` (a ZIP) in `<boot-manifest-hash, upper case hex>/usr/local/standalone/firmware/Baseband/Mav25/`.
  The bridge takes them and drops them; the modem never gets them.

## Calls: `pong_cell_voice=1` (not tried on the phone; sound only with `pong_audio=7`)
**Without `pong_audio=7` and `voice.cal` in the firmware pack a call connects but neither side hears anything. With them the sound is written but has never run. That includes emergency calls: do not rely on this phone for emergencies.**
Nothing here ever starts, answers or ends a call: iOS alone does, and its QMI VOICE requests pass unchanged.
- VoLTE is the modem's own IMS. It asks service 0x302 (IMS DCM, port 0x4006) for a session on the APN `ims`; `sdx70/ims` opens it with WDS on
  multiplexer id 5 (SIM 1) or 6 (SIM 2), and the modem uses the address itself. `modem` shows `ims asked refused bearer error registered
  voice service calls granted`; `registered=2`, `voice service=2` and `bearer=1` mean that calls over IMS are ready.
- What the sound driver does (`drivers/PongAudio/PongVoice.h`, `docs/audio.md`; interface: `sdx70/include/QcomSdx70Baseband.h`):
  - `qcom_sdx70_set_voice_callbacks()` once. `on_call_grant(call, sub, vsid)`: open the voice path. `on_call_end()`: close it.
    `on_early_media(.., active)`: network ringing tone, downlink only. `on_local_ringback(.., active)`: play an own ringing tone.
  - The callbacks run on the modem's thread under the bridge's lock: only store the values and wake the sound thread, never call back.
    While the path is open, ask `qcom_sdx70_voice_native_active(call)` at least each second and close it when false (it lapses after 11 s).
  - The grant comes for calls over IMS only. A call that the network moves to 2G or 3G gets none.
- The path is modem to audio DSP directly; iOS's CPU carries no speech. On the DSP (AudioReach, VCPM), over GPR to APM: map memory; open the
  RX graph (modem to earpiece) and the TX graph (microphone to modem); set VSID `0x11c05000` (SIM 1) or `0x11dc5000` (SIM 2); register the
  voice calibration (`0x01001008`); configure the endpoints; prepare and start RX, then TX; at the end stop, deregister (`0x01001009`), close.
  UniXNU_marble does exactly this on the same chip family: `package/audio/MarbleVoiceGraph.h` (order), `MarbleVoiceProbe.inc`,
  `MarbleVoiceMedia.inc`. Graphs and calibration must come from pong's own `acdbdata/waipio_qrd/QRD_acdb_cal.acdb`; marble's packs do not
  fit. pandora-ios's `tools/ios-hyper/audio/vcpmblob.py` documents how the calibration is built from such a file.

## The IMEI and the radio calibration
The modem keeps them in its EFS (`modemst1`, `modemst2`, `fsg`, `fsc`). A lost or damaged EFS cannot be repaired.
- **Nothing here writes to storage.** `NativeUfs/PongEfsRead.h` can only issue READ(10), and only on that LUN. The shared command path
  refuses every write outside LUN 0. `tests/test_pong_efs_read.py` holds both to it. Never add a way to save the EFS.
- It reads only from stage 5 on, and only when name, size and partition table are as recorded. **The sizes are not recorded yet**
  (`kEfsParts`, zeros), so stage 5 refuses until they are.
- What the modem writes goes to the RAM copy and is lost at the stop. The copy is zeroed then. It is never logged, hashed or sent.
- No request of this driver asks for the IMEI, ICCID, IMSI, number or network name, and no log shows an address.

## Firmware
`tools/fwpack/fwpack.py build --modem ...` packs `modem.mbn`, `ipa_fws.mbn` and `modem_pr.tar`. A pack from before stage 3 lacks the last two.
Loading takes 107 MB of RAM for a few seconds; `modem_pr.tar` keeps 14 MB.

## Files
- `PongModem27.cpp`: checks, start, stop, the loop, the console. It compiles `DitingPower/DitingAdsp.cpp` again with the modem's numbers.
- `PongModemServices.h`: QRTR. `PongModemFiles.h`: locator and TFTP. `PongRmtfs.h`: the EFS service. `PongModemClients.h`: QMI requests.
- `PongIpa.h`, `PongIpa27.h`: the IPA. `ipa/`: headers of UniXNU_marble (BSD-2-Clause-Patent, `LICENSE`) and `coachz_ipa_qmi.h` of
  QcomSdx70Baseband (BSD-2-Clause), unchanged.
- `PongCommCenter27.h`, `PongCommCenterGate.h`: the board side of `sdx70/`, the CommCenter bridge of QcomSdx70Baseband (from UniXNU's xigua and
  marble ports and Trogdor-ipadOS), unchanged, with only the files it includes; licence per file, `sdx70/LICENSE`.
- `PongCell.h`, `PongCellNet.cpp`: `en1` (`../PongSensors/LICENSE.APSL-2.0`, after hackios-xnu-kernel-darwin).

Tests: `tests/test_pong_modem.py`, `tests/test_pong_efs_read.py`.

## Reading `modem` at stages 6 and 7
- `dms modes 5@31s 0@48s`: the modem's operating mode and when it changed: 0 online, 1 low power, 3 offline, 5 "shutting down" (pong's says
  it after the start), 6 low power that survives a restart. `last` is the mode we asked for, `error` its answer: 34 (52) not ready, 3c (60) not
  allowed from there, 10000 no answer, 10002 not answered yet.
- `uim`: per slot, card 1 present, state 7 ready, 2 PIN needed. `no file`: what the modem asked for and did not get.

## A modem that stops itself
`DOG detects stalled initialization` is its watchdog: a start-up task still waits. At stages 2 to 4 that is expected, for want of the EFS
service (stage 5); two other ports saw the same text with it missing or silent. An IPA whose firmware does not run makes it stop too.

## Why iOS uses en1
iOS makes network services for new interfaces on its first boot only (configd's `ifnamer.c`, `updateInterfaces`), so an `en1` that comes
later got none, and no DHCP. The registry property `HiddenConfiguration` on a built-in interface makes configd add one by itself each time:
DHCP, after Wi-Fi in the order, never saved, not listed in Settings. Seen on the phone (run combo-4). `modem` shows how far it came: `taken=1` (configd took the interface), `dhcp` and
`answered`, `configured=1` (it has an address), then `out` and `in`.

## Not proven
The fake modem and fake IPA in the tests do what UniXNU_marble's code expects; pong's may not. The addresses are pong's own (compared with
its FDT). PAS id 4 and crash item 421 come from Linux's `sm8450_mpss_resource`; the IPA's register values, metadata at 0x9ee00000 and no
`load_state` message to the AOP come from UniXNU_marble (SM7475). After a stop the modem and the
IPA cannot start again until the phone restarts.

## GPS

Set up as in UniXNU-zizhan: register, engine lock none (0x3e), start. gpsd's sandbox forbids `sysctl-write`; XNU skips that question for
our two entries only (`patches/xnu-ios27/pong-gnss-sysctl.patch`), whose handler answers nobody but Apple's gpsd.

`PongGnss.h` is the client of the modem's QMI LOC service (16). iOS's `gpsd` loads `tools/gnss/gnss_device.cpp` in place of the library for
Apple's own receiver (profile, `[location]`: two words of a path, in memory), and that reads `kern.pong_gnss` once a second. Only `gpsd` may
read it; no log or console answer holds a position. The receiver stops 15 s after its last reader. The console's `modem` prints a `gps` line:
service, wanted, running, reports, fixes, satellites heard and tracked, engine, technology, last error.

Not done: predicted orbits (XTRA), so a first position needs open sky and can take minutes; the satellite list for iOS; emergency positioning.
Steps are not counted.
