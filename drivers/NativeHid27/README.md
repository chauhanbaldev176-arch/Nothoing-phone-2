# NativeHid27

The board-independent half of diting's `drivers/DitingTouch`, unchanged except that the console's `buttons` counts presses per key and that the buttons are a
Consumer Control device, not a keyboard (`hid-keyboard=1` brings the keyboard layout back):
`NativeHidInput27.cpp` (the HID bridge that consumes the `native_touch_*` seqlock) and
`DitingButtons27.cpp` (PMK8350 PON + PM8350 GPIO6 keys; pong's PPIDs 0x013 / 0x18d match diting).
The touch producer for pong is `drivers/PongTouch/PongTouch27.cpp` (Goodix Berlin-D), which
replaces `DitingTouch27.cpp` in `scripts/build-pong-ios27-drivers.py`.
