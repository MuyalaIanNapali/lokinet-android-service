#!/bin/bash
# Light real-network check (SNApp start, one sequential e2e pass, G26 outage test) guarded by a
# network-health watchdog over 10-ping windows to 1.1.1.1: everything is stopped on >=50% loss,
# >1 s average RTT, or >20% loss in two consecutive windows (the host's Wi-Fi adapter has jammed
# under this load, G28).
#
#   tools/light-test.sh OUTDIR [PHONE]     PHONE=1: also run tools/phone-e2e.sh at the end
set -u
S=${1:?usage: light-test.sh OUTDIR [PHONE]}
phone=${2:-0}
mkdir -p "$S"
cd "$(dirname "$0")/.." || exit 1
A=pi5cg419si4f8kgm9jxjdqi7fe849zwuikj6m8fthaagmkbnppoo.loki
probe=build-host/release/tools/lokinet-probe

stop_all() {
    pgrep -f 'tools/g26-recovery.sh|tools/e2e.sh|tools/phone-e2e.sh' | xargs -r kill
    pgrep -x lokinet-probe | xargs -r kill
    adb shell 'pkill -f lokinet-helper' >/dev/null 2>&1
    docker network connect bridge lokinet-test-snapp 2>/dev/null
    docker stop lokinet-test-snapp >/dev/null 2>&1
}
# The watchdog may still be stopping things (docker stop): wait for it before exiting.
aborted() { [ -e "$S/abort" ] && { wait "$wd" 2>/dev/null; echo "aborted by watchdog"; exit 1; }; }

rm -f "$S/abort"
(
    bad=0
    while true; do
        r=$(ping -c10 -i1 -W2 1.1.1.1 2>/dev/null | tail -2 | tr '\n' ' ')
        loss=$(grep -oE '[0-9.]+% packet loss' <<<"$r" | cut -d% -f1)
        avg=$(grep -oE '= [0-9.]+/[0-9.]+' <<<"$r" | cut -d/ -f2)
        echo "$(date +%H:%M:%S) ping loss=${loss:-100}% avg=${avg:-na}ms" >>"$S/ping.txt"
        # The adapter jam (G28) shows as stalled sends / multi-second RTT; a single lossy window
        # is ordinary noise.  Stop on >=50% loss, >1 s RTT, or >20% loss twice in a row.
        if [ "${loss%.*}" -gt 20 ] 2>/dev/null; then bad=$((bad + 1)); else bad=0; fi
        if [ -z "$avg" ] || [ "${loss%.*}" -ge 50 ] || [ "${avg%.*}" -gt 1000 ] || [ "$bad" -ge 2 ]; then
            echo "$(date +%H:%M:%S) WATCHDOG: network degraded (loss=${loss:-100}% avg=${avg:-na}ms), stopping everything"
            touch "$S/abort"
            stop_all
            exit 0
        fi
    done
) &
wd=$!
trap 'kill $wd 2>/dev/null' EXIT

echo "$(date +%H:%M:%S) starting SNApp"
timeout 900 ./contrib/server/run-test-server.sh 4 || { echo "SNApp failed to come up"; exit 1; }
aborted
echo "$(date +%H:%M:%S) e2e (sequential, warm data dirs)"
./tools/e2e.sh "$probe" "$A" 4 "$S/e2e" >"$S/e2e.txt" 2>&1
cat "$S/e2e.txt"
aborted
echo "$(date +%H:%M:%S) outage test"
./tools/g26-recovery.sh "$probe" "$A" 150
aborted
if [ "$phone" = 1 ]; then
    echo "$(date +%H:%M:%S) phone helper test"
    ./tools/phone-e2e.sh "$A"
    aborted
fi
docker logs lokinet-test-snapp >"$S/daemon.log" 2>&1
echo "$(date +%H:%M:%S) done"
