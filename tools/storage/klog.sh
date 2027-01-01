#!/bin/bash
# The kernel's whole log from a running iOS, over USB, without a restart. usage: klog.sh OUT   (local only: it names nearby networks)
cd "$(dirname "$0")"; L=/mnt/c/Users/Public/pong-live.txt; at=0; : > "$1"
for i in $(seq 40); do
 rm -f $L; timeout 40 python3 -B console.py send "log $at" >/dev/null 2>&1
 next=$(tr -d '\r' < $L 2>/dev/null | sed -n 's/^LOG next=//p' | tail -1); size=$(tr -d '\r' < $L 2>/dev/null | sed -n 's/^LOG from=.* size=//p' | tail -1)
 [ -n "$next" ] && [ "$next" -gt "$at" ] || { echo "stopped at $at"; exit 1; }
 tr -d '\r' < $L | sed -n '/^LOG from=/,/^LOG next=/p' | sed '1d;$d' >> "$1"; at=$next
 [ "$at" -ge "$size" ] && { wc -l < "$1"; exit; }
done
