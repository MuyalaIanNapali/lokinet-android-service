#!/bin/bash
# Finding G49: does a sustained Lokinet UDP stream get the sending device's network throttled, and when?
#
#   tools/g49-trigger.sh laptop|redmi SIZE INTERVAL_MS MAX_MIN SNAPP.loki [HOPS]
#
# Runs a UDP echo stream (the probe, back to back in 5 min chunks) from the laptop or from the phone
# on adb, while pinging 1.1.1.1 every 10 s from the laptop and (for the phone) from the phone too.
# Stops the stream at the first sustained degradation (2 ping rounds in a row on the sending device
# with >= 20 % loss or > 500 ms average) or after MAX_MIN minutes, then waits for 3 clean rounds and
# reports onset and recovery times.  Disrupts the network on purpose: run only with the owner's OK.
set -uo pipefail
src=$1; size=$2; ival=$3; maxmin=$4; addr=$5; hops=${6:-2}
root=$(cd "$(dirname "$0")/.." && pwd); dev=/data/local/tmp
count=$(( 300000 / ival ))   # packets per 5 min chunk
probe_cmd() {
    if [ "$src" = redmi ]; then
        adb shell "cd $dev && LD_LIBRARY_PATH=. ./lokinet-probe --hops $hops --data-dir $dev/lokinet-probe-dd --ready-timeout 120 udp-echo $addr:7000 --count $count --size $size --interval $ival 2>/dev/null | grep 'UDP RESULT'" | tr -d '\r'
    else
        "$root/build-host/release/tools/lokinet-probe" --hops "$hops" --data-dir "$HOME/.cache/lokinet-e2e/g49" --ready-timeout 120 udp-echo "$addr:7000" --count "$count" --size "$size" --interval "$ival" 2>/dev/null | grep 'UDP RESULT'
    fi
}
pingrow() {  # who -> "loss avg"
    local l
    if [ "$1" = phone ]; then l=$(adb shell "ping -c 5 -i 0.5 -q -W 2 1.1.1.1" 2>/dev/null | tr -d '\r' | tail -2 | tr '\n' ' ')
    else l=$(ping -c 5 -i 0.5 -q -W 2 1.1.1.1 | tail -2 | tr '\n' ' '); fi
    local loss avg
    loss=$(grep -oE '[0-9]+% packet loss' <<<"$l" | cut -d% -f1); avg=$(grep -oE '= [0-9.]+/[0-9.]+' <<<"$l" | cut -d/ -f2)
    echo "${loss:-100} ${avg:-9999}"
}
bad() { awk -v l="$1" -v a="$2" 'BEGIN{exit !(l>=20 || a>500)}'; }
watch_dev=laptop; [ "$src" = redmi ] && watch_dev=phone
(while true; do probe_cmd; done) > /tmp/g49-stream.txt 2>&1 &
sp=$!
t0=$(date +%s); onset=""; streak=0
echo "$(date +%T) stream started: $src, $size B every $ival ms, $hops hops"
while [ $(( $(date +%s) - t0 )) -lt $(( maxmin * 60 )) ]; do
    read -r ll la < <(pingrow laptop); pl=""; pa=""
    [ "$src" = redmi ] && read -r pl pa < <(pingrow phone)
    echo "$(date +%T) +$(( $(date +%s) - t0 ))s laptop loss=$ll avg=$la${pl:+ | phone loss=$pl avg=$pa}"
    if [ "$watch_dev" = phone ]; then w_l=$pl; w_a=$pa; else w_l=$ll; w_a=$la; fi
    if bad "$w_l" "$w_a"; then streak=$((streak + 1)); else streak=0; fi
    if [ $streak -ge 2 ]; then onset=$(( $(date +%s) - t0 )); break; fi
    sleep 10
done
kill $sp 2>/dev/null; pkill -P $sp 2>/dev/null; [ "$src" = redmi ] && adb shell "pkill -f '[l]okinet-probe'" >/dev/null 2>&1; pkill -f "lokinet-probe .*g49" 2>/dev/null
ts=$(date +%s)
echo "$(date +%T) stream stopped: ${onset:+degraded after ${onset}s}${onset:-no degradation in ${maxmin} min}"
grep 'UDP RESULT' /tmp/g49-stream.txt | tail -3
if [ -n "$onset" ]; then
    clean=0
    while [ $(( $(date +%s) - ts )) -lt 1800 ]; do
        if [ "$watch_dev" = phone ]; then read -r l a < <(pingrow phone); else read -r l a < <(pingrow laptop); fi
        echo "$(date +%T) recovery +$(( $(date +%s) - ts ))s loss=$l avg=$a"
        if bad "$l" "$a"; then clean=0; else clean=$((clean + 1)); fi
        [ $clean -ge 3 ] && break
        sleep 10
    done
    echo "RESULT onset ${onset}s, recovered $(( $(date +%s) - ts ))s after the stream stopped"
else
    echo "RESULT no throttle in ${maxmin} min"
fi
