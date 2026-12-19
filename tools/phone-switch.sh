#!/bin/bash
# Network-switch check of the Android helper on a real phone (finding G44's main real case).
#
#   tools/phone-switch.sh SNAPP.loki [SECONDS] [ABI]     (default 1200 s, arm64-v8a)
#
# Starts the helper under `adb shell`, opens one tunnel to the SNApp's HTTP port and GETs through
# it (via `adb forward`) every 3 s.  Each probe also records the phone's route to the internet
# (wlan0 = Wi-Fi, rmnet* = mobile data).  Whoever is holding the phone switches Wi-Fi off and on;
# for every change of interface the script prints how long the tunnel took to serve a GET again.
# Ends after SECONDS, or early when the file $STOP (default /tmp/phone-switch.stop) appears.
set -uo pipefail
snapp=${1:?usage: phone-switch.sh SNAPP.loki [SECONDS] [ABI]}
dur=${2:-1200}
abi=${3:-arm64-v8a}
stop=${STOP:-/tmp/phone-switch.stop}; rm -f "$stop"
root=$(cd "$(dirname "$0")/.." && pwd)
helper="$root/build-android/out/$abi/liblokinet_helper.so"
dev=/data/local/tmp
out=${OUT:-$(mktemp -d /tmp/phone-switch.XXXXXX)}; mkdir -p "$out"
[ -f "$helper" ] || { echo "no helper at $helper"; exit 1; }

adb push "$helper" "$dev/lokinet-helper" >/dev/null || exit 1
adb shell chmod 755 "$dev/lokinet-helper"
coproc H { adb shell -T "cd $dev && exec ./lokinet-helper --data-dir $dev/lokinet-switch 2>$dev/lokinet-switch.log"; }
exec {hin}>&"${H[1]}" {hout}<&"${H[0]}"
eval "exec ${H[1]}>&-"
t0=$(date +%s); next_id=1
read_until() {
    local line deadline=$(($(date +%s) + $2))
    while [ "$(date +%s)" -lt "$deadline" ]; do
        if IFS= read -r -t 5 -u "$hout" line; then
            echo "$line" >>"$out/pipe.jsonl"
            if grep -qE "$1" <<<"$line"; then echo "$line"; return 0; fi
        fi
    done
    return 1
}
request() { local id=$next_id; next_id=$((next_id + 1)); echo "{\"id\":$id,${1}}" >&"$hin"; read_until "\"id\":$id[,}]" 60; }
finish() { adb forward --remove tcp:28090 >/dev/null 2>&1; exec {hin}>&-; wait "$H_PID" 2>/dev/null
           adb pull "$dev/lokinet-switch.log" "$out/helper.log" >/dev/null 2>&1; echo "logs: $out"; }

read_until '"ev":"hello"' 30 >/dev/null || { echo "FAIL no hello"; finish; exit 1; }
read_until '"value":"(ready|failed)"' 480 | grep -q ready || { echo "FAIL not ready"; finish; exit 1; }
echo "$(date +%T) ready after $(($(date +%s) - t0)) s"
r=$(request "\"op\":\"tcp\",\"host\":\"$snapp\",\"port\":18080")
hp=$(grep -oE '"local_port":[0-9]+' <<<"$r" | cut -d: -f2)
[ -n "$hp" ] || { echo "FAIL no tunnel: $r"; finish; exit 1; }
adb forward tcp:28090 "tcp:$hp" >/dev/null

iface() { adb shell ip route get 1.1.1.1 2>/dev/null | grep -oE 'dev [a-z0-9_]+' | cut -d' ' -f2; }
cur=$(iface); echo "$(date +%T) network: ${cur:-none}"
since=""; okrun=0; fails=0; changes=0; recovered=0
while [ $(($(date +%s) - t0)) -lt "$dur" ] && [ ! -e "$stop" ]; do
    now=$(iface)
    if [ "$now" != "$cur" ]; then
        echo "$(date +%T) network: ${cur:-none} -> ${now:-none}"
        cur=$now; since=$(date +%s); changes=$((changes + 1))
    fi
    s=$(curl -s -o /dev/null -m 20 -w '%{http_code} %{time_total}' http://127.0.0.1:28090/index.html)
    echo "$(date +%T) ${cur:-none} $s" >>"$out/gets.log"
    if [ "${s%% *}" = 200 ]; then
        if [ -n "$since" ]; then
            echo "$(date +%T) first OK GET on ${cur:-none} $(($(date +%s) - since)) s after the change"
            since=""; recovered=$((recovered + 1))
        fi
        [ $okrun = 0 ] && [ $fails -gt 0 ] && echo "$(date +%T) GETs OK again after $fails failures"
        okrun=$((okrun + 1)); fails=0
    else
        [ $fails = 0 ] && echo "$(date +%T) GET failing (${s:-no reply}) on ${cur:-none}"
        fails=$((fails + 1)); okrun=0
    fi
    sleep 3
done
[ -n "$since" ] && echo "$(date +%T) NOT recovered on ${cur:-none} after $(($(date +%s) - since)) s"
echo "RESULT changes=$changes recovered=$recovered"
finish
