#!/bin/bash
# Deterministic regression test for finding G26 (a client that lost every relay session never
# re-dialled).  Cuts the running test SNApp off the network long enough for all its link sessions
# to die, reconnects it, and requires it to dial new relays and serve a request again.
#
#   tools/g26-recovery.sh PROBE SNAPP.loki [OUTAGE_SECONDS]   (default 150)
#
# Needs the container from contrib/server/run-test-server.sh, already up and serving.
set -uo pipefail
probe=$1
addr=$2
outage=${3:-150}
c=lokinet-test-snapp
net=bridge

logs() { docker logs --since "$1" "$c" 2>&1 | sed 's/\x1b\[[0-9;]*m//g'; }
mkdir -p "$HOME/.cache/lokinet-e2e/g26"
get() { "$probe" --hops 4 --data-dir "$HOME/.cache/lokinet-e2e/g26" --ready-timeout 300 get "$addr:18080" /index.html 2>/dev/null | tail -n1; }

echo "== baseline"
r=$(get); echo "$r"
case $r in "RESULT OK"*) ;; *) echo "RESULT FAIL baseline request failed; SNApp not healthy"; exit 1 ;; esac

t0=$(date -u +%Y-%m-%dT%H:%M:%SZ)
echo "== disconnecting $c from $net for ${outage}s"
docker network disconnect "$net" "$c" || exit 1
sleep "$outage"
lost=$(logs "$t0" | grep -c 'no usable relay sessions.*established=0')
echo "no-session warnings during outage: $lost"

t1=$(date -u +%Y-%m-%dT%H:%M:%SZ)
echo "== reconnecting"
docker network connect "$net" "$c" || exit 1

ok=0
for _ in $(seq 1 300); do
    # grep -c, not -q: with pipefail, -q's early exit SIGPIPEs the producer and reads as failure
    if [ "$(logs "$t1" | grep -c 'session with router .* established')" -gt 0 ]; then ok=1; break; fi
    sleep 1
done
dials=$(logs "$t1" | grep -c 'pending session at .* timed out')
sessions=$(logs "$t1" | grep -c 'session with router .* established')
echo "after reconnect: established=$sessions timed-out-dials=$dials"
if [ "$ok" != 1 ]; then echo "RESULT FAIL no relay session within 300 s of reconnect (G26)"; exit 1; fi

# Give the endpoint time to rebuild paths and republish its introset, then serve a request.
# Wait for the confirmed publish: since G44 the first link comes back seconds after the reconnect,
# well before the new introset is out, and a request sent then finds the pre-outage introset with
# dead intros (seen twice: request 1 failed, request 2 passed).
for _ in $(seq 1 300); do
    [ "$(logs "$t1" | grep -c 'IntroSet publish confirmed')" -gt 0 ] && break
    sleep 1
done
echo "first confirmed publish after reconnect: $(logs "$t1" | grep -m1 'IntroSet publish confirmed' | sed -E 's/^\[[0-9-]+ ([0-9:]+)\].*/\1/') UTC"
for i in 1 2 3; do
    r=$(get); echo "request $i after reconnect: $r"
    case $r in "RESULT OK"*) echo "RESULT PASS recovered (outage ${outage}s, $lost no-session warnings)"; exit 0 ;; esac
done
echo "RESULT FAIL relay sessions came back but requests still fail"
exit 1
