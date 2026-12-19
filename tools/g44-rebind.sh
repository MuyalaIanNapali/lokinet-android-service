#!/bin/bash
# Regression test for finding G44: slow recovery after our public address changes.
#
# Moves the running test SNApp to a new container IP without an outage (the old IP is removed,
# so replies to the old NAT mapping are dropped; the host NAT gives the new IP a new public
# port).  To the relays this looks like a phone moving from Wi-Fi to mobile data: our old links
# stay alive on their side for up to 5 min and they refuse new links from our identity meanwhile.
# Each round then times the first confirmed introset publish and the first successful GET by a
# fresh client.
#
#   tools/g44-rebind.sh PROBE SNAPP.loki [ROUNDS] [LIMIT_SECONDS]   (default 2 rounds, 420 s)
#
# Needs the container from contrib/server/run-test-server.sh (CAP_NET_ADMIN), up and serving.
# Rounds alternate between a spare IP and the original one; the original is restored on exit.
# PAUSE=SECONDS waits that long more before each move (keeps rounds as far apart as slow ones).
set -uo pipefail
probe=$(readlink -f "$1")
addr=$2
rounds=${3:-2}
limit=${4:-420}
c=lokinet-test-snapp

orig=$(docker exec "$c" ip -4 -o addr show eth0 | awk '{print $4}' | head -n1)   # e.g. 172.17.0.3/16
gw=$(docker exec "$c" ip route show default | awk '{print $3}' | head -n1)
prefix=${orig#*/}
spare=${SPARE_IP:-172.17.0.250}
if docker network inspect bridge -f '{{range .Containers}}{{.IPv4Address}} {{end}}' | grep -qw "$spare/$prefix"; then
    echo "spare IP $spare is in use" >&2; exit 1
fi

move_to() {  # move_to IP/PREFIX
    docker exec "$c" sh -c "ip addr flush dev eth0 && ip addr add $1 dev eth0 && ip route replace default via $gw dev eth0"
}
restore() { move_to "$orig" >/dev/null 2>&1; }
trap restore EXIT

logs() { docker logs --since "$1" "$c" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
dd="$HOME/.cache/lokinet-e2e/g44"; mkdir -p "$dd"
get() { timeout 90 "$probe" --hops 4 --data-dir "$dd" --ready-timeout 60 get "$addr:18080" /index.html 2>/dev/null | tail -n1; }

wait_healthy() {  # a confirmed publish in the last 2 min and a working GET
    for _ in $(seq 1 40); do
        if [ "$(logs 2m | grep -c 'IntroSet publish confirmed')" -gt 0 ]; then
            case $(get) in "RESULT OK"*) return 0 ;; esac
        fi
        sleep 15
    done
    return 1
}

fails=0
for r in $(seq 1 "$rounds"); do
    if [ $((r % 2)) = 1 ]; then to="$spare/$prefix"; else to="$orig"; fi
    sleep "${PAUSE:-0}"
    wait_healthy || { echo "round $r: RESULT FAIL SNApp not healthy before the move"; exit 1; }
    t0=$(date -u +%Y-%m-%dT%H:%M:%SZ); s0=$(date +%s)
    move_to "$to" || { echo "round $r: could not move the SNApp to $to"; exit 1; }
    echo "round $r: $(date +%T) moved SNApp to $to"
    got=""; pub=""
    while [ $(( $(date +%s) - s0 )) -lt "$limit" ]; do
        if [ -z "$pub" ]; then
            t=$(logs "$t0" | grep 'IntroSet publish confirmed' | head -n1 | sed -E 's/^\[[0-9-]+ ([0-9:]+)\].*/\1/')
            [ -n "$t" ] && pub=$(( $(date -u -d "$(date -u +%F) $t" +%s) - s0 ))
        fi
        if [ -n "$pub" ]; then
            res=$(get); el=$(( $(date +%s) - s0 ))
            case $res in "RESULT OK"*) got=$el; break ;; esac
        else
            sleep 5
        fi
    done
    l=$(logs "$t0")
    rej=$(grep -c 'remote closed by' <<<"$l"); cool=$(grep -c 'closed our new link at once' <<<"$l")
    new=$(grep 'session with router .* established' <<<"$l" | grep -oE '\[[a-z0-9]+\.snode\]' | sort -u | wc -l)
    if [ -n "$got" ]; then
        echo "round $r: PASS publish ${pub}s, first OK GET ${got}s; remote-closes=$rej cooldowns=$cool relays-linked=$new"
    else
        echo "round $r: FAIL no OK GET within ${limit}s (publish ${pub:-none}s); remote-closes=$rej cooldowns=$cool relays-linked=$new"
        fails=$((fails + 1))
    fi
done
restore; trap - EXIT
echo "SNApp back on $orig"
[ "$fails" = 0 ] && echo "RESULT PASS ($rounds rounds)" || echo "RESULT FAIL ($fails of $rounds rounds)"
[ "$fails" = 0 ]
