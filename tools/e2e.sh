#!/bin/bash
# End-to-end check against the test SNApp (contrib/server/run-test-server.sh), Phase 6.4.
#
#   tools/e2e.sh PROBE SNAPP_ADDR [CLIENT_HOPS] [OUTDIR]
#
# Runs host lokinet-probe clients one at a time against the TUN daemon's test backends:
#   TCP 18080 (HTTP, via quic-listen), TCP 18081 (echo, via quic-listen), UDP 7000 (echo, via TUN),
#   and TCP 18099 (not in quic-listen: must be refused).
# Prints a result table; exit code = number of failed cases.
#
# Gentle on the local network (finding G28: cold clients in parallel dial hundreds of relays,
# which tripped the host's Wi-Fi router):
#   - cases run sequentially (PARALLEL=1 restores the old all-at-once mode);
#   - each case keeps its node DB in E2E_DATA_DIR/<case> (default ~/.cache/lokinet-e2e), so
#     clients warm-start instead of exploring from scratch (E2E_DATA_DIR=none: fresh each time).
set -uo pipefail
probe=$(readlink -f "${1:?usage: e2e.sh PROBE SNAPP [HOPS] [OUTDIR]}")
snapp=${2:?usage: e2e.sh PROBE SNAPP [HOPS] [OUTDIR]}
hops=${3:-4}
conns=${CONNECTIONS:-}   # optional: probe --connections N (router link sessions)
out=${4:-$(mktemp -d /tmp/e2e.XXXXXX)}
mkdir -p "$out"
parallel=${PARALLEL:-0}
datadir=${E2E_DATA_DIR:-$HOME/.cache/lokinet-e2e}

declare -A cmd
cmd[get-reuse]="get $snapp:18080 /index.html --count 5 --reuse"
cmd[get-1m]="get $snapp:18080 /1m.bin"
cmd[echo-1m]="echo $snapp:18081 --bytes 1048576"
cmd[echo-half]="echo $snapp:18081 --bytes 1048576 --half-close"
cmd[udp-160]="udp-echo $snapp:7000 --count 200 --size 160 --interval 20"
cmd[udp-1200]="udp-echo $snapp:7000 --count 100 --size 1200 --interval 20"
cmd[refused]="get $snapp:18099 /"
run_case() {
    local name=$1 dd=()
    if [ "$datadir" != none ]; then
        mkdir -p "$datadir/$name"
        dd=(--data-dir "$datadir/$name")
    fi
    # shellcheck disable=SC2086
    "$probe" --hops "$hops" ${conns:+--connections "$conns"} "${dd[@]}" --ready-timeout 480 \
        ${cmd[$name]} >"$out/$name.out" 2>"$out/$name.log"
}
pids=()
for name in get-reuse get-1m echo-1m echo-half udp-160 udp-1200 refused; do
    if [ "$parallel" = 1 ]; then run_case "$name" & pids+=($!); else run_case "$name"; fi
done
for p in "${pids[@]}"; do wait "$p"; done

fails=0
printf '%-10s %-6s %s\n' CASE RESULT DETAIL
for name in get-reuse get-1m echo-1m echo-half udp-160 udp-1200 refused; do
    f="$out/$name.out"
    detail=$(grep -hE '^(READY|GET|ECHO|UDP RESULT|TUNNEL FAIL|NOTREADY)' "$f" | sed 's/^READY \([0-9]*\) ms .*/ready=\1ms/' | tr '\n' ';' | cut -c1-260)
    if [ "$name" = refused ]; then
        # must NOT get an HTTP response
        if grep -q '^GET 0 OK' "$f"; then res=FAIL; elif grep -q '^READY' "$f"; then res=PASS; else res=FAIL; fi
    elif grep -q '^RESULT OK' "$f" || grep -q '^UDP RESULT received=[1-9]' "$f"; then
        res=PASS
    else
        res=FAIL
    fi
    printf '%-10s %-6s %s\n' "$name" "$res" "$detail"
    [ "$res" = PASS ] || fails=$((fails + 1))
done
echo "client hops=$hops  logs: $out"
exit $fails
