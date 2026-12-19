#!/bin/bash
# Regression test for finding G45: after a short outage the SNApp waited the full republish
# interval (150 s from its last, failed attempt) before publishing again, although new paths were
# ready seconds after the network came back.
#
# Cuts the test SNApp off the docker network for OUTAGE seconds (default 60: long enough for all
# paths to die and every republish to fail, short enough that the old 150 s interval has not run
# out at reconnect), reconnects it and times the first confirmed introset publish after that.
#
#   tools/g45-outage.sh [ROUNDS] [OUTAGE_SECONDS] [LIMIT_SECONDS]   (default 3, 60, 300)
#
# Needs the container from contrib/server/run-test-server.sh, up and publishing.
set -uo pipefail
rounds=${1:-3}
outage=${2:-60}
limit=${3:-300}
c=lokinet-test-snapp
net=bridge
logs() { docker logs --since "$1" "$c" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
trap 'docker network connect "$net" "$c" >/dev/null 2>&1' EXIT

fails=0
for r in $(seq 1 "$rounds"); do
    for _ in $(seq 1 60); do   # healthy: a confirmed publish in the last 3 min
        [ "$(logs 3m | grep -c 'IntroSet publish confirmed')" -gt 0 ] && break; sleep 10
    done
    docker network disconnect "$net" "$c" || exit 1
    t0=$(date -u +%Y-%m-%dT%H:%M:%SZ); echo "round $r: $(date +%T) disconnected for ${outage}s"
    sleep "$outage"
    died=$(logs "$t0" | grep -c 'path looks dead')
    docker network connect "$net" "$c" || exit 1
    t1=$(date -u +%Y-%m-%dT%H:%M:%SZ); s1=$(date +%s)
    pub=""
    while [ $(( $(date +%s) - s1 )) -lt "$limit" ]; do
        if [ "$(logs "$t1" | grep -c 'IntroSet publish confirmed')" -gt 0 ]; then pub=$(( $(date +%s) - s1 )); break; fi
        sleep 2
    done
    l=$(logs "$t1")
    path=$(grep -m1 'is built, took' <<<"$l" | sed -E 's/^\[[0-9-]+ ([0-9:]+)\].*/\1/')
    if [ -n "$pub" ]; then
        echo "round $r: PASS confirmed publish ${pub}s after reconnect (first new path at ${path:-?} UTC; ${died} paths died in the outage)"
    else
        echo "round $r: FAIL no confirmed publish within ${limit}s of reconnect (first new path at ${path:-none}; ${died} paths died)"
        fails=$((fails + 1))
    fi
    sleep 30
done
[ "$fails" = 0 ] && echo "RESULT PASS ($rounds rounds)" || echo "RESULT FAIL ($fails of $rounds rounds)"
[ "$fails" = 0 ]
