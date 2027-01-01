# What iOS expects from a real iPhone, and what pong gives it

Made 2027-01-01 from the iPhone18,2's own kernel (663 driver classes), iOS's shared libraries (109 of those classes are named there) and launchd's hardware events.
Rule: give iOS the service it looks for, with real values from this phone. "Seen" means seen on the phone. Redo the list: scratch steps in HANDOFF, 2027-01-01.

| Part | On a real iPhone | On pong | State |
|---|---|---|---|
| Speed control | AppleCLPC places thread groups and sets clocks from frame work; AppleDieTempController limits heat | DitingCpuPolicy27: groups placed, clock from load every 8 ms, own heat limit | partly: the drawing thread and the main thread share the one X2; clock during a page move not measured yet |
| Thermal | SMC sensors through HID | PongTemperatureService ("Tarc", "NAND CH0 temp") | built, not seen |
| Haptics | AppleSPUHapticsAudioDriver + AHSFirmwareReadyNotifier | Actuator device + the notifier | built, not seen |
| Motion, compass | AppleSPU HID services, model from /product product-id | six HID services; product-id added | motion seen; compass not; the new id not seen |
| Auto-brightness | AppleSPU ambient light | PongAlsService | not working yet |
| GPU | AGX | NativeMetal on Adreno 730, interface AGXAccelerator | seen |
| GPU priority by app | IOGPU role from runningboardd | PongGpuRoleClient takes the role, does not use it | built, not seen |
| Display | AppleCLCD2, one interrupt per frame | DPU scanout, 120 Hz | seen |
| Video | AppleAVD (decode), AppleAVE2 (encode) | VideoToolbox paravirtual device | decode seen (YouTube); encode not checked |
| Pictures | AppleJPEGDriver, AppleM2ScalerCSCDriver | nothing | missing: iOS does it on the CPU |
| Neural Engine | H11ANEIn | nothing | missing: model services stay off |
| Camera | AppleH16CamIn | nothing | missing |
| Modem | AppleBasebandPCI* | PongModem | seen: calls, SMS, data |
| Wi-Fi | AppleBCMWLAN, interrupt driven | ath11k; interrupt vector asked for, polling as fallback | seen; whether the interrupt arrives is not measured |
| AirDrop | second radio interface (AWDL) | nothing; wifip2pd off | missing |
| GPS | AppleEmbeddedGPSControl | modem's GPS through gpsd | partly |
| Battery | AppleSmartBatteryManager | DitingBattery | seen |
| NFC, Face ID, secure part | AppleStockholm, ApplePearlSEP, AppleSEPManager | nothing | missing; Apple's own keys are not imitated |

Useless work found by this comparison, fixed in the build of 2027-01-01: thermalmonitord's new HID connection every 5 s, services asked for in vain about 400 times, network records it could not read.
