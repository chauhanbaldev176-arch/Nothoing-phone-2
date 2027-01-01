# Build 3: ten features the iPhone's way

Asked for by the user, 2027-01-01. Rule: first how iOS and the hardware talk on a real iPhone, then our side gives the same answers from this phone's own chips.
"Read" = read in 24B156's files (entitlements, drivers, libraries). "Reading" = our interpretation. Nothing here is built unless it says so.

## The ten points
| # | Feature | On a real iPhone | On pong today | To build | Source, licence | Pass test |
|---|---|---|---|---|---|---|
| 1 | Passcode | keybagd and SpringBoard ask AppleKeyStore; it checks the code with the secure chip (read: keybagd's rights) | NativeKeyStoreEvents answers "no passcode, nothing locked" | the change, check and remove requests, wrong-try delay, a salted check value kept on disk | NamiOS learnings/userland.md 146-199 (MIT/APSL by folder) | set, lock, unlock, wrong code, remove, all after a restart |
| 2 | Compass | sensor chip -> HID service -> locationd; model from /product | HID service there, product id in build 1 | only what build 1's test leaves open | own | needle follows the phone |
| 3 | Bluetooth sound | bluetoothd sends coded music over the radio link; audiomxd mixes it | radio link and pairing there; sound never tried | fix what a headset test shows; calls in a headset go through the DSP: later | mayfly (same chip, music worked on iOS 16.5; MIT) | 10 min of music, no drop |
| 4 | Hotspot | wifid starts an access point as `ap1`; misd does addresses and sharing | the Wi-Fi driver only joins networks | access point in the ath11k port, interface `ap1`, the link to misd | pandora hotspot.c (read licence first), s20-Jesvi hotspot.md | a laptop gets online, calls still arrive |
| 5 | Siri | corespeechd hears, assistantd asks Apple with the device's identity | not seen in any log | start the services, on-device part only | ios-hyper (says it works; not known how) | answers "set a timer" |
| 6 | Auto-brightness | light sensor -> HID service -> backboardd (CoreBrightness) | HID service there; values also pushed in by our add-on inside backboardd | one road only: the HID service. The same for orientation | NamiOS, OneiOS drivers/brightness (MIT) | cover the sensor: dims; lamp: brightens |
| 7 | 5G | CommCenter reads the modem's NR state | the state is read: LTE=2, NR=0 in calls-104 | allow NR in the mode request, show the icon | NX729J (BSD-2-Clause-Patent) | 5G shown where Android shows it; 5 calls in a row still fine |
| 8 | Call recording | callservicesd records call sound that passes through iOS (reading) | the voice goes modem <-> DSP and never through iOS | a listening tap in the DSP that fills "Baseband Voice"; iOS's spoken notice to both sides stays | pandora (read licence first) | both voices in the file, call unharmed |
| 9 | Video recording | the app -> VideoToolbox -> AppleAVE2 | the decoder's channel (AppleVideoToolboxParavirtualization) is in use; its encoder half is in VtHost.cpp, compiled out (QCOM_IRIS_ENABLE_ENCODER) | the encoder device in IrisMedia, then switch it on | onepluspad-2pro-macos VideoEnc* (BSD-2-Clause-Patent) | screen recording plays back, processor stays low |
| 10 | AirPlay | airplayd -> the same video encoder (read: airplayd may open AppleVideoToolboxParavirtualization) | not tried | nothing of its own expected after 9 | - | needs the user's TV |

## Five shared roots, so nothing is built twice
- **A Sensors (2, 6):** everything through HID services; the pushed values inside backboardd go. Likely also ends the 1 s orientation wait at the Speaker button: that wait is in audiomxd, where our add-on is not (to prove).
- **B Video encoder (9, 10).** Later also the camera.
- **C Wi-Fi second interface (4).** Later also AirDrop.
- **D Call sound (8).** Highest risk: calls.
- **E Modem 5G (7).** Second highest risk: calls.
- Alone: passcode (1), Bluetooth sound (3), Siri (5).

## How all ten go into one build without one fault sinking it
Each root has its own boot switch. Same kernel, two images: everything on, and everything new off. D, E and passcode start off and are switched on one at a time, last.
Passcode: tested only after a console command that removes it has worked. It locks the screen but does not encrypt: the secure chip is missing.

## Order
1. Build 1 runs: compass, Settings search, Photos, swipes. **User: headset for a minute.**
2. Build 2 = Speaker, sound, Wi-Fi, battery, **plus listeners for build 3**: does iOS use the light HID service, which Siri services start, what the modem says about 5G.
3. Code for build 3 in this order: A, 3, B, 1, 5, C, E, D. Each compiled and tested on the PC as it is finished.
4. Build 3 only when all parts compile, their tests pass and builds 1 and 2 are proven. A part that is not ready goes in switched off, and the user is told.

## Not certain
- Siri: Apple's servers want a genuine device's identity, which we do not imitate. Perhaps only the on-device part works.
- Hotspot: whether the chip's firmware can be access point and client at once here.
- Call recording: whether the DSP image has the tap module; if "Baseband Voice" gets sound, iOS may play it a second time.
