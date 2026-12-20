#!/bin/bash
# Builds and starts the test SNApp container (patched 0.9.16 daemon in TUN mode + test backends).
#
#   contrib/server/run-test-server.sh [HOPS]     (default HOPS=4)
#
# Needs Docker with permission to grant NET_ADMIN and /dev/net/tun.  The key file lives in the
# named volume "lokinet-snapp-data", so the .loki address stays the same across restarts.
# Prints the SNApp address once the daemon has published it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
daemon=${DAEMON:-"$HOME/AndroidStudioProjects/lokinet-daemon-build/build/daemon/lokinet"}
hops=${1:-2}   # plan R10 (2026-12-19): 2 server hops

ctx=$(mktemp -d)
trap 'rm -rf "$ctx"' EXIT
cp "$daemon" "$ctx/lokinet"
cp "$here/Dockerfile" "$here/lokinet.ini" "$here/start.sh" "$ctx/"
cp "$root/tools/echo-server.py" "$ctx/"
docker build -q -t lokinet-test-snapp "$ctx" >/dev/null

docker rm -f lokinet-test-snapp >/dev/null 2>&1 || true
docker run -d --name lokinet-test-snapp \
    --cap-add NET_ADMIN --device /dev/net/tun \
    -e HOPS="$hops" -e LOKINET_NGTCP2_LOG="${LOKINET_NGTCP2_LOG:-}" -e LOGLEVEL="${LOGLEVEL:-info}" \
    -e LOKINET_KEEP_DEAD_PATHS="${LOKINET_KEEP_DEAD_PATHS:-}" -e LOKINET_TEST_ABANDON_PATH="${LOKINET_TEST_ABANDON_PATH:-}" -e LOKINET_FAST_INTROS="${LOKINET_FAST_INTROS:-}" \
    -v lokinet-snapp-data:/var/lib/lokinet \
    lokinet-test-snapp >/dev/null

echo "waiting for the SNApp to publish its address (cold start can take minutes)..."
for _ in $(seq 1 600); do
    logs=$(docker logs lokinet-test-snapp 2>&1 | sed 's/\x1b\[[0-9;]*m//g')
    addr=$(grep -oE 'endpoint:[a-z0-9]{52}\.loki' <<<"$logs" | grep -v ':yyyyyyyy' | head -n1 | cut -d: -f2 || true)
    if [ -n "$addr" ] && grep -q "introset publish confirmed\|published introset\|(re)publishing introset" <<<"$logs"; then
        echo "SNAPP $addr (hops=$hops)"
        exit 0
    fi
    sleep 1
done
echo "SNApp did not come up; see: docker logs lokinet-test-snapp" >&2
exit 1
