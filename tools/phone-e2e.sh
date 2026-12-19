#!/bin/bash
# On-device check of the Android helper (HELPER_CONTRACT v1) against the test SNApp.
#
#   tools/phone-e2e.sh SNAPP.loki [ABI]          (default ABI arm64-v8a; ANDROID_SERIAL picks a device)
#
# Pushes build-android/out/<ABI>/liblokinet_helper.so to /data/local/tmp, runs it under `adb shell`
# with its control pipe driven from here, then exercises its loopback TCP tunnels from the host via
# `adb forward`.  Test traffic therefore leaves through the phone's own network, not this machine's.
# Cases: hello/ready, get-reuse (5 GETs on fresh connections), get-1m, echo-1m, close+reopen.
# UDP is not covered (adb forward is TCP-only).
set -uo pipefail
snapp=${1:?usage: phone-e2e.sh SNAPP.loki [ABI]}
abi=${2:-arm64-v8a}
root=$(cd "$(dirname "$0")/.." && pwd)
helper="$root/build-android/out/$abi/liblokinet_helper.so"
dev=/data/local/tmp
out=$(mktemp -d /tmp/phone-e2e.XXXXXX)
[ -f "$helper" ] || { echo "no helper at $helper"; exit 1; }

adb push "$helper" "$dev/lokinet-helper" >/dev/null || exit 1
adb shell chmod 755 "$dev/lokinet-helper"

# -T: no pty, so stdin EOF reaches the helper (contract: stdin EOF -> clean exit).
coproc H { adb shell -T "cd $dev && exec ./lokinet-helper --data-dir $dev/lokinet-e2e 2>$dev/lokinet-e2e.log"; }
exec {hin}>&"${H[1]}" {hout}<&"${H[0]}"
# Close the coproc's own copy of the write end, or closing {hin} never delivers EOF.
eval "exec ${H[1]}>&-"
t0=$(date +%s)
next_id=1

# read_until PATTERN TIMEOUT: echo the first stdout line matching PATTERN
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
request() {  # request JSON-without-id -> reply line
    local id=$next_id; next_id=$((next_id + 1))
    echo "{\"id\":$id,${1}}" >&"$hin"
    read_until "\"id\":$id[,}]" 60
}
fails=0
result() { printf '%-12s %-5s %s\n' "$1" "$2" "$3"; [ "$2" = PASS ] || fails=$((fails + 1)); }

hello=$(read_until '"ev":"hello"' 30) && result hello PASS "$hello" || { result hello FAIL "no hello"; exit 1; }
st=$(read_until '"value":"(ready|failed)"' 480)
if grep -q '"ready"' <<<"$st"; then
    result ready PASS "ready after $(($(date +%s) - t0)) s"
else
    result ready FAIL "not ready in 480 s"; exec {hin}>&-; wait; exit 1
fi

port_of() { grep -oE '"local_port":[0-9]+' <<<"$1" | cut -d: -f2; }
r=$(request "\"op\":\"tcp\",\"host\":\"$snapp\",\"port\":18080"); hp=$(port_of "$r")
r=$(request "\"op\":\"tcp\",\"host\":\"$snapp\",\"port\":18081"); ep=$(port_of "$r")
[ -n "$hp" ] && [ -n "$ep" ] || { result tunnels FAIL "http=$hp echo=$ep"; exec {hin}>&-; wait; exit 1; }
adb forward tcp:28080 "tcp:$hp" >/dev/null && adb forward tcp:28081 "tcp:$ep" >/dev/null

ok=0; detail=""
for i in 1 2 3 4 5; do
    s=$(curl -s -o /dev/null -m 60 -w '%{http_code}/%{time_total}s' http://127.0.0.1:28080/index.html)
    detail+="$s "; [ "${s%%/*}" = 200 ] && ok=$((ok + 1))
done
[ $ok = 5 ] && result get-reuse PASS "$detail" || result get-reuse FAIL "$ok/5 $detail"

s=$(curl -s -o "$out/1m.bin" -m 180 -w '%{http_code} %{size_download}B %{time_total}s' http://127.0.0.1:28080/1m.bin)
[ "$(cut -d' ' -f2 <<<"$s")" = 1048576B ] && result get-1m PASS "$s" || result get-1m FAIL "$s"

s=$(python3 - <<'EOF'
import socket, os, time, threading
data = os.urandom(1 << 20); got = bytearray(); t = time.time()
s = socket.create_connection(("127.0.0.1", 28081), timeout=60)
def rd():
    while len(got) < len(data):
        b = s.recv(65536)
        if not b: break
        got.extend(b)
th = threading.Thread(target=rd); th.start(); s.sendall(data); th.join(180)
print(f"{len(got)}/{len(data)} match={bytes(got) == data} {time.time() - t:.1f}s")
EOF
)
grep -q 'match=True' <<<"$s" && result echo-1m PASS "$s" || result echo-1m FAIL "$s"

r=$(request "\"op\":\"close\",\"local_port\":$hp")
r=$(request "\"op\":\"tcp\",\"host\":\"$snapp\",\"port\":18080"); hp2=$(port_of "$r")
adb forward tcp:28080 "tcp:$hp2" >/dev/null
s=$(curl -s -o /dev/null -m 60 -w '%{http_code}' http://127.0.0.1:28080/index.html)
[ "$s" = 200 ] && result reopen PASS "close $hp, reopen $hp2" || result reopen FAIL "status $s"

adb forward --remove tcp:28080; adb forward --remove tcp:28081
ts=$(date +%s); exec {hin}>&-; wait "$H_PID" 2>/dev/null
result clean-exit PASS "stdin EOF -> exit in $(($(date +%s) - ts)) s"
adb pull "$dev/lokinet-e2e.log" "$out/helper.log" >/dev/null 2>&1
echo "logs: $out"
exit $fails
