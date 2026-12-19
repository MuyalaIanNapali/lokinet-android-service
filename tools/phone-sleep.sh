#!/bin/bash
# Phone deep sleep and battery check (plan §6.9 R8, R9).
#
#   tools/phone-sleep.sh start SNAPP.loki [STREAM_AT_MIN] [STREAM_MIN]   (default 35, 10)
#   ... unplug the phone, screen off, leave it alone ...
#   tools/phone-sleep.sh check SNAPP.loki
#
# start: runs the helper on the phone detached from adb (nohup, control pipe is a FIFO held open on
#   the device: `tail -f` of a plain file, since mkfifo is refused in /data/local/tmp), opens a tcp tunnel to :18080, checks one GET, resets batterystats, and schedules a
#   call-like UDP stream on the device (the probe's udp-echo: 160 B every 20 ms) STREAM_AT_MIN
#   minutes later for STREAM_MIN minutes.  Then it tells you to unplug.
# check (after plugging back in): time to the first OK GET through the same tunnel, helper alive,
#   time skips / clock events in its log, CPU seconds it used, the stream's result, and the battery
#   drain and per-uid power estimate from batterystats (the helper runs as the shell uid, 2000).
set -uo pipefail
cmd=${1:?usage: phone-sleep.sh start|check SNAPP.loki [STREAM_AT_MIN] [STREAM_MIN]}
snapp=${2:?snapp address}
at=${3:-35}
dur=${4:-10}
root=$(cd "$(dirname "$0")/.." && pwd)
dev=/data/local/tmp/sleeptest
abi=arm64-v8a
lport=28097
dsh() { adb shell "$@" | tr -d '\r'; }

if [ "$cmd" = start ]; then
    dsh "pkill -f '[l]okinet-helper'; pkill -f '[l]okinet-probe'; pkill -f '[t]ail -f ctl'; pkill -f '[s]tream-start'; rm -rf $dev; mkdir -p $dev"
    adb push "$root/build-android/out/$abi/liblokinet_helper.so" $dev/lokinet-helper >/dev/null
    adb push "$root/build-android/out/$abi/lokinet-probe" $dev/lokinet-probe >/dev/null
    adb push "$root/build-android/out/$abi/liblokinet.so" $dev/liblokinet.so >/dev/null
    dsh "chmod 755 $dev/lokinet-helper $dev/lokinet-probe; cd $dev && touch ctl"
    # stdin is `tail -f ctl`, which never ends, so the helper never sees EOF while adb is gone;
    # requests are appended to ctl
    dsh "cd $dev && (setsid nohup sh -c 'tail -f ctl | ./lokinet-helper --data-dir $dev/data > out.jsonl 2> helper.log' > /dev/null 2>&1 &)"
    for _ in $(seq 1 300); do dsh "grep -q '\"value\":\"ready\"' $dev/out.jsonl" && break; sleep 1; done
    dsh "grep -q '\"value\":\"ready\"' $dev/out.jsonl" || { echo "helper not ready"; exit 1; }
    dsh "echo '{\"id\":1,\"op\":\"tcp\",\"host\":\"$snapp\",\"port\":18080}' >> $dev/ctl"
    for _ in $(seq 1 60); do p=$(dsh "grep '\"id\":1' $dev/out.jsonl" | grep -oE '"local_port":[0-9]+' | cut -d: -f2); [ -n "$p" ] && break; sleep 1; done
    [ -n "${p:-}" ] || { echo "no tunnel"; exit 1; }
    echo "$p" > /tmp/phone-sleep.port
    adb forward tcp:$lport tcp:$p >/dev/null
    echo "GET before: $(curl -s -m 60 -o /dev/null -w '%{http_code} %{time_total}s' http://127.0.0.1:$lport/index.html)"
    # call-like stream later, on the device: 160 B every 20 ms for STREAM_MIN minutes.  Wait by the
    # wall clock: `sleep` on Android does not count time spent suspended (seen: a 35 min sleep had
    # not ended after 49 min, ~22 min of them in suspend).
    n=$((dur * 60 * 50))
    dsh "cd $dev && (setsid nohup sh -c 'until [ \$(date +%s) -ge $(( $(date +%s) + at * 60 )) ]; do sleep 20; done; date > stream-start.txt; LD_LIBRARY_PATH=. ./lokinet-probe --hops 4 --data-dir $dev/probe --ready-timeout 120 udp-echo $snapp:7000 --count $n --size 160 --interval 20 > stream.txt 2>&1; date > stream-end.txt' > /dev/null 2>&1 &)"
    hp=$(dsh "pidof lokinet-helper")
    dsh "cat /proc/$hp/stat" | awk '{print $14+$15}' > /tmp/phone-sleep.cpu0
    dsh "dumpsys batterystats --reset" >/dev/null
    dsh "dumpsys battery | grep -m1 -E '^ +level:'" | tee /tmp/phone-sleep.battery0
    date +%s > /tmp/phone-sleep.t0
    echo "helper pid $hp, tunnel 127.0.0.1:$p on the phone; stream at +$at min for $dur min"
    echo ">>> Unplug the phone now, turn the screen off, and leave it alone for at least $((at + dur + 5)) minutes."
    exit 0
fi

if [ "$cmd" = check ]; then
    t0=$(cat /tmp/phone-sleep.t0); p=$(cat /tmp/phone-sleep.port)
    echo "unplugged period: about $(( ($(date +%s) - t0) / 60 )) min since start"
    hp=$(dsh "pidof lokinet-helper")
    echo "helper alive: ${hp:-NO}"
    adb forward tcp:$lport tcp:$p >/dev/null
    s0=$(date +%s); got=""
    for _ in $(seq 1 60); do
        r=$(curl -s -m 30 -o /dev/null -w '%{http_code}' http://127.0.0.1:$lport/index.html)
        [ "$r" = 200 ] && { got=$(( $(date +%s) - s0 )); break; }
        sleep 2
    done
    echo "first OK GET after plugging back in: ${got:-none within ~30 min}${got:+ s}"
    [ -n "$hp" ] && echo "helper CPU while unplugged: $(( ( $(dsh "cat /proc/$hp/stat" | awk '{print $14+$15}') - $(cat /tmp/phone-sleep.cpu0) ) )) ticks (1/100 s)"
    echo "time skips / clock events in the helper log: $(dsh "grep -ciE 'timeskip|time skip|clock|jump' $dev/helper.log")"
    dsh "grep -iE 'timeskip|time skip' $dev/helper.log | tail -3"
    echo "stream: $(dsh "cat $dev/stream-start.txt $dev/stream-end.txt 2>/dev/null | tr '\n' ' '")"
    dsh "tail -n 2 $dev/stream.txt"
    echo "battery: $(cat /tmp/phone-sleep.battery0) -> $(dsh "dumpsys battery | grep -m1 -E '^ +level:'")"
    dsh "dumpsys batterystats" > /tmp/phone-sleep.batterystats.txt
    grep -E "^ +Uid 2000:|^ +Uid shell|Computed drain|Capacity:|Estimated power use" -A0 /tmp/phone-sleep.batterystats.txt | head -8
    grep -E "Uid 2000:|u0a.*lokinet" /tmp/phone-sleep.batterystats.txt | head -3
    echo "full batterystats: /tmp/phone-sleep.batterystats.txt"
    adb pull $dev/helper.log /tmp/phone-sleep.helper.log >/dev/null 2>&1 && echo "helper log: /tmp/phone-sleep.helper.log"
    exit 0
fi
echo "unknown command $cmd"; exit 1
