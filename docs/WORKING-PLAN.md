# How we work, and where we are

**Goal:** iOS 27 on the Nothing Phone (2) behaves like it does on an iPhone 17 Pro Max: same speed in use, same functions, same reliability. Android and its data stay untouched.
**Limits, said openly:** the chip is slower and the parts differ, so "like an iPhone" means the pass tests below. Apple's device identity and keys are not imitated.

## Protocol: one problem goes through these steps, in order
| Step | Role | Done when |
|---|---|---|
| 1 Pick | manager | it is the top open line of the board. ONE line in work at a time (plus the build or study that runs by itself) |
| 2 Target | manager | how a real iPhone does it is written down with its source, and the pass test has a number |
| 3 Measure | tester | the fault is seen in a log or on film, with a number from before |
| 4 Cause | research | the cause is proven, not likely. Look at what we already have, then all shared repos; not solved in one test: search for more finished builds |
| 5 Fix | developer | built the iPhone's way; each changed file compiles alone; its test passes |
| 6 Challenge | reviewer | someone tries to prove it wrong: what breaks, heat, calls, data, licence |
| 7 Build | manager | only through the build gate |
| 8 Run | tester | same swipes, same order, before and after; all regression lines checked |
| 9 Decide | manager | pass: tick and bookmark. No gain: take it out. Written in HANDOFF.md either way |

**Build gate (all five, else no build):** every change has a proven cause; files compile and tests pass; the run's test list is written; the fallback image is named; at least one board line can change its state by it.
**Run gate:** no call active, phone charged, short run, back to Android, logs saved.
**Stop rule:** the same fault survives two fixes: stop, go back to step 4, no third try.
**Side finds:** go on the board under "Found", not into the work at hand, unless they block it or it is one safe line for a build already planned.
**Report to the user:** what was proven, what was not, what is next. "Fixed" only after it was seen on the phone.

## Must never get worse (checked in every run; calls by the user)
Two-way voice, Mute, SMS, mobile data, Wi-Fi, sound, YouTube, torch, no flicker, boot menu, no restart. Baselines never deleted: boot-calls89, boot-calls66.

## Board
States: **OK** seen on the phone. **BUILT** in an image, not seen. **CODE** written, in no image. **PART** works partly. **OPEN** not working. **MISSING** no driver.

| # | Part | Pass test | State | Next step |
|---|---|---|---|---|
| 1 | Calls in and out, voice | 5 calls in a row, both hear each other, none missed | OK (user, 2027-01-01), count not done | keep |
| 2 | Call Speaker | bottom speaker is heard within 1 s of the tap | PART: works, takes about 5 s | CODE for the two 2 s waits (all94); then the 1 s orientation wait |
| 3 | Left page and App Library | at most 2 late frames per swipe | PART: 19-25 late (left 59-84 fps, was 58-67; App Library 49-82, was 56) | drawing thread stays on core 7 (core 6 was no better, calls-105); next: who waits in the App Library |
| 4 | Home pages | at most 2 late frames per swipe | PART, 99-112 fps, 5-31 late | frame signals (docs/clpc-study.md): listen, then floor 50/80/100 |
| 5 | Background errors | no fault of ours repeats in a 10 min log | BUILT + CODE | compare errs with calls-104 |
| 6 | Settings search | results within 1 s | BUILT | boot-calls92 |
| 7 | Photos | opens, shows, scrolls, no crash | OPEN, cause unknown | test in boot-calls92 |
| 8 | Haptics | keys, switches and long press are felt | BUILT | boot-calls92 |
| 9 | Idle use, heat | less than 2 % of a core for our drivers at rest; battery per hour against Android | CODE | battery reports, Wi-Fi checks (commit 8036d23) |
| 10 | GPS | position within 30 s in the open | PART | log check without positions |
| 11 | Compass, auto-brightness | compass turns with the phone; screen follows the light | BUILT / OPEN | product id in boot-calls92 |
| 12 | Wi-Fi like an iPhone's | wakes by interrupt, live bars, radio sleeps | PART + CODE | live signal; then power save |
| 13 | App Store apps, Weather, Stocks | open and load | OPEN | only ordinary faults; identity is out |
| 14 | Camera | photo and video, all lenses | MISSING | read NX729J and ios-hyper first |
| 15 | AirDrop | file to and from an iPhone | MISSING | read ios-hyper first |
| 16 | Photo hardware (JPEG, scaler), video encoding | not on the processor | MISSING | after 14 |
| 17 | NFC, Face ID, AI chip | - | MISSING | last |
| 18 | Sound quality | user: music and voice clean, as loud as Android | PART: harsh | CODE: slower limiter (4-7 % distortion -> below 1 %); then the phone's own speaker processing on the ADSP (README.speakers.md) |
| 19 | iMessage, FaceTime | a message and a call to an iPhone | OPEN, identity is out | no port found has them; SMS stays the way. FaceTime also needs 14 and 16 |
| 20 | Bluetooth sound, keyboards, controllers | music and a call in a headset | music WORKS (calls-107); no sound in calls | the DSP's voice route for a headset |
| 21 | Build 3: passcode, compass, Bluetooth sound, hotspot, Siri, auto-brightness, 5G, call recording, video recording, AirPlay | per point in build3-plan.md | planned | docs/build3-plan.md |
| 22 | After a call: keyboard and home swipe | both work right after every call | BROKEN in calls-105 (one call) | sample SpringBoard while it is stuck, before any restart |
| 23 | Apps from outside the App Store | Feather and Telegram open and stay after a restart | boot-calls99: every app fills the screen; Nicegram, Mangatan, VLC, Yattee, Feather open; Spotube aborts (its own clock_gettime), Brave stays on its start picture (calls-111) | Brave left open a few minutes; another Spotube release |
| 24 | Left page off | swipe right does nothing, page gone | FAILED: the setting is off, the page still shows | find what SpringBoard checks |
| 25 | Settings rows without icons (Bluetooth, Battery, Passcode, SOS) | every row has its icon | seen in calls-105 | find which icon lookup fails |
| 26 | Text after a call | a call the other side ends says ended, not failed | BUILT: 390 -> 145, all97 | one call ended by each side |
| 27 | One island in a call | no second black island below the first | BUILT: add-on 95n8 | look at the screen in a call |
| 28 | Journal opens | opens and stays | cause area known: a missing picture on its empty page | find which ImageResource is nil |

**Found, not picked:** iOS's sound server waits 1 s for the phone's orientation at every call start and Speaker tap ("Orientation blocking: timeout exceeded", calls-104): see why no first value comes; the call line's clock runs at 48 kHz while it says 16 kHz; NearbySync asks iCloud every 5 s; program with pid 346 not identified; scan of the three new ports for lines 14 and 15.

**In work now:** nothing running. boot-calls99 is tested (calls-111) and in the boot menu; next is the fault list for one package build.
**Order after that:** 1-2 with the user, 4, 9, 7, 10-12, 13, 14, 15, 16, 17.
