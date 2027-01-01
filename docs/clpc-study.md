# An iPhone's speed controller (CLPC), and the same thing for pong

> **Corrected 2027-01-01 (agents/clpc/design.md, checked in sys_work_interval.c):** iOS sends at most *start*. *Update* and *finish* are skipped in libsystem_kernel while the instance number at +8 is 0, and our kernel never writes one. So stage 1 = give out a number, then count. In the simulator the gain is a lower X2 clock, hardly fewer late frames.

Study of 2027-01-01. Nothing here is built or measured on pong yet.

## How an iPhone does it
Sources: Apple's patents US11360820B2 / US10599481B2 (a description, not proof of what ships), XNU's open half (osfmk/arm/machine_routines.h).
1. Each thread group (an app, the drawing server) tells the kernel: this frame starts now, must be done by then, is done (work interval start / update / finish with a deadline).
2. Share used = (finish - start) / (deadline - start). 1.0 is just in time. Besides it: load, waiting time for a core, delay, disk work.
3. Each value has a target. The differences, each times a constant, add up to one number 0..1 per group ("control effort"). It rises when frames get tight and falls when there is room.
4. The number picks the kind of core and its clock; the highest wish in a cluster wins. Heat and power limits cap the number.

## What pong does now
- iOS sends start/update/finish (operations 6, 7, 8 of work_interval_ctl). Our kernel answers "done" and drops them (UniXNU's native-work-interval-instance.patch, written for audio).
- DitingCpuPolicy.h looks at the load every 8 ms. Floor while the picture moves: A710 50 % of the cap, 70 % once frames are already late; X2 80 %.
- Groups: only "background and utility slow, all else fast"; the kernel offers 10 more callbacks.

## What finished ports do
| Port | Signal | Result they report |
|---|---|---|
| venus (Xiaomi 11) | the same operations 6/7/8, for the drawing server; floor until the deadline; 100 % under a finger, 60 % for frames without one | Control Center: 62.1 fps at 100 %, 59.9 at 80 % |
| NamiOS | frame shown -> 95 % for 300 ms; own controller places groups; main thread kept on big cores; widget GPU work held back | switcher: late frames 6.1 -> 1.9 %; home 82.6 -> 88.1 % on time. But placement alone: no gain |
| elden (Xiaomi 14 class) | drawing threads of programs sent to the prime core | not stated |
| Scion (Galaxy S9) | a counter of these signals only, and a simulator for governors (tools/gov-replay) | not stated |

NamiOS's iOS 27.3 sends no older-style notify, only 6/7/8: about 10 a second at rest, more while animating.

## Plan for pong
1. **Listen.** Take 6/7/8 in the kernel, count per program: frames, share used, missed. No change of speed. Answers: does iOS 27.2.1 send deadlines on pong, and do late frames go with low clocks?
2. **Test the cheap part in the same build.** Floor switchable from the console: 50 / 80 / 100 %, same swipes filmed, in the order A B B A.
3. **Close the loop**, only if 1 and 2 show that speed is the limit: per cluster, effort += K * (share - 0.7), clock = effort * cap, at once up, slowly down; heat cap stays on top. Groups with frame deadlines get the fast cores.
4. Same signal for the GPU clock.

If late frames also come at full clock, the controller will not help them: then the work per frame is the limit (28 ms per widget shell).

Code rule: venus's own additions are under a licence of their own (check before copying); write ours. The message's layout is not in Apple's published source: read it from libsystem_kernel of 24B156 first.
