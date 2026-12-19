#!/bin/bash
# Phase 6.6: path length vs latency.  For each server hop count, restart the test SNApp with it,
# then for each client hop count run (sequentially, warm data dirs) a UDP echo (100 x 160 B,
# 20 ms apart) and 5 GETs on one tunnel.  Aborts if the host uplink degrades (>=50 % ping loss).
#
#   tools/hops-matrix.sh OUTDIR ["SERVER_HOPS..."] ["CLIENT_HOPS..."]    (defaults "4 2 1" "4 2 1")
set -u
out=${1:?usage: hops-matrix.sh OUTDIR [SERVER_HOPS] [CLIENT_HOPS]}
server_hops=${2:-4 2 1}
client_hops=${3:-4 2 1}
cd "$(dirname "$0")/.." || exit 1
probe=build-host/release/tools/lokinet-probe
A=pi5cg419si4f8kgm9jxjdqi7fe849zwuikj6m8fthaagmkbnppoo.loki
mkdir -p "$out"

healthy() {
    local loss
    loss=$(ping -c5 -i0.5 -W2 1.1.1.1 2>/dev/null | grep -oE '[0-9.]+% packet loss' | cut -d% -f1)
    [ "${loss%.*}" -lt 50 ] 2>/dev/null
}

printf '%-3s %-3s %-44s %s\n' S C UDP GET | tee "$out/summary.txt"
for s in $server_hops; do
    healthy || { echo "uplink degraded; stopping" | tee -a "$out/summary.txt"; break; }
    docker stop lokinet-test-snapp >/dev/null 2>&1
    timeout 900 ./contrib/server/run-test-server.sh "$s" >"$out/server-$s.txt" 2>&1 \
        || { echo "server hops=$s failed to start" | tee -a "$out/summary.txt"; continue; }
    sleep 20  # let the SNApp's paths settle after publishing
    for c in $client_hops; do
        healthy || { echo "uplink degraded; stopping" | tee -a "$out/summary.txt"; break 2; }
        dd="$HOME/.cache/lokinet-e2e/hops-c$c"; mkdir -p "$dd"
        u=$(timeout 400 "$probe" --hops "$c" --data-dir "$dd" --ready-timeout 300 \
            udp-echo "$A:7000" --count 100 --size 160 --interval 20 2>"$out/udp-s$s-c$c.log" \
            | grep 'UDP RESULT' | sed -E 's/.*received=([0-9]+)\/[0-9]+ loss=([0-9.]+%).*min=([0-9.]+) median=([0-9.]+) p95=([0-9.]+).*/loss=\2 min=\3 med=\4 p95=\5/')
        g=$(timeout 400 "$probe" --hops "$c" --data-dir "$dd" --ready-timeout 300 \
            get "$A:18080" /index.html --count 5 --reuse 2>"$out/get-s$s-c$c.log" \
            | tee "$out/get-s$s-c$c.out" | grep -oE 'first_byte_ms=[0-9-]+' | cut -d= -f2 | paste -sd, -)
        printf '%-3s %-3s %-44s ttfb_ms=%s\n' "$s" "$c" "${u:-FAIL}" "${g:-FAIL}" | tee -a "$out/summary.txt"
    done
    docker logs lokinet-test-snapp >"$out/daemon-$s.log" 2>&1
done
docker stop lokinet-test-snapp >/dev/null 2>&1
