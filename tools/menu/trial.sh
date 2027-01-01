#!/bin/bash
# usage: trial.sh IMAGE   One start of a menu image, nothing flashed; says which system came up and shows the menu's note.
A=/mnt/c/platform-tools/adb.exe; F=/mnt/c/platform-tools/fastboot.exe; T=~/hakios/pong-ios27/tools/storage
if [ "$(timeout 5 $F devices 2>/dev/null | grep -c fastboot)" = 0 ]; then
  [ "$($A shell dumpsys telephony.registry 2>/dev/null | grep -m1 -o 'mCallState=.')" = "mCallState=0" ] || { echo "in a call or not in Android: not now"; exit 1; }
  timeout 40 python3 -B $T/install.py verify | tail -1; timeout 20 $A reboot bootloader; for i in $(seq 20); do timeout 5 $F devices 2>/dev/null | grep -q fastboot && break; sleep 1; done
fi
timeout 60 $F boot "$(wslpath -w "$1")" 2>&1 | tr -d '\r' | tail -1; date +%T
for i in $(seq 12); do a=$(timeout 4 $A devices 2>/dev/null | grep -cE "device.?$"); c=$(flock /tmp/pong-console.lock timeout 5 python3 -B $T/console.py send status 2>/dev/null | head -c 80 | tr '\n' ' '); [ "$a" -gt 0 -o -n "$c" ] && break; done
echo "$(date +%T) android=$a ios=${c:0:60}"; [ "$a" -gt 0 ] && sleep 3 && $A shell su -c "head -c 1500 /sys/fs/pstore/console-ramoops-0" | tr -d '\r' | head -7 | cut -c1-500
