#!/bin/bash
# Records one iOS session over USB until the phone leaves: the whole kernel log (log.txt) and every change of the call, SMS, modem reset and
# sound counters with the time (events.txt). usage: record.sh DIR   Other console commands meanwhile: flock /tmp/pong-console.lock python3 -B console.py ...
# local only: the log names nearby networks
cd "$(dirname "$0")"; D=$1; L=/mnt/c/Users/Public/pong-live.txt; old=; lost=0
[ -d "$D" ] || { echo "no folder $D"; exit 1; }
exec 9>/tmp/pong-console.lock
ask() { flock 9; rm -f $L; timeout 20 python3 -B console.py send "$1" >/dev/null 2>&1; tr -d '\r' < $L 2>/dev/null > "$D/.reply"; flock -u 9; }
while [ $lost -lt 12 ]; do
 ask "log 66000"  # the ring's newest half: positions count from its oldest byte, so they move with every line
 if grep -qa '^LOG next=' "$D/.reply"; then lost=0; python3 -I join-log.py "$D/.reply" "$D/log.txt"; else lost=$((lost+1)); sleep 2; continue; fi
 ask modem; now=$(grep -aE '^(ui|call|reset|ims) ' "$D/.reply")
 ask audio; now="$now"$'\n'$(grep -aE '^(CALL|MIC|AUDIO) ' "$D/.reply" | sed -E 's/ (periods_done|periods|inflight|dropped_replies)=[-0-9]+//g')
 [ "$now" != "$old" ] && { date +%T; diff <(echo "$old") <(echo "$now") | sed -n 's/^> //p'; } >> "$D/events.txt"
 old=$now; sleep 1
done
echo "the phone left at $(date +%T)" >> "$D/events.txt"; rm -f "$D/.reply"
