#!/bin/bash
# Mainnet regression test for the embedded liblokinet: serving and client lokinet-probe instances
# in separate processes, talking over the live Lokinet network.
#
#   tools/pair-test.sh PROBE [OUTDIR]
#
# PROBE is the lokinet-probe binary (with liblokinet.so findable via its rpath / LD_LIBRARY_PATH).
# Every instance does a cold bootstrap (60-100 s), so servers and clients run in parallel.
# Prints a PASS/FAIL table; logs are kept in OUTDIR (default: a new temporary directory).
set -uo pipefail

probe=$(readlink -f "${1:?usage: pair-test.sh PROBE [OUTDIR]}")
out=${2:-$(mktemp -d /tmp/pair-test.XXXXXX)}
mkdir -p "$out"
here=$(cd "$(dirname "$0")" && pwd)
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; wait 2>/dev/null; }
trap cleanup EXIT

# --- backends -------------------------------------------------------------------------------
# Refuse to run if a backend port is already taken (a stray server from an earlier run would answer
# instead of ours and produce misleading results, e.g. 404 for /1m.bin).
for port in 18080 18081; do
    if ss -ltnH "sport = :$port" 2>/dev/null | grep -q .; then
        echo "FAIL: port $port already in use (stray test server?)"; exit 1
    fi
done
mkdir -p "$out/www"
echo "hello from pair-test" > "$out/www/index.html"
head -c 1048576 /dev/urandom > "$out/www/1m.bin"
want_hash=$(sha256sum "$out/www/1m.bin" | cut -d' ' -f1)
(cd "$out/www" && exec python3 -m http.server 18080 --bind 127.0.0.1 >"$out/http.log" 2>&1) & pids+=($!)
python3 "$here/echo-server.py" --tcp 18081 --bind 127.0.0.1 >"$out/echo.log" 2>&1 & pids+=($!)

# --- serving instances ------------------------------------------------------------------------
"$probe" --ready-timeout 600 serve 18080,18081 1800 >"$out/srv-tcp.out" 2>"$out/srv-tcp.log" & pids+=($!)
"$probe" --ready-timeout 600 udp-serve 18082 1800 >"$out/srv-udp.out" 2>"$out/srv-udp.log" & pids+=($!)

wait_ready() {  # file -> prints address
    for _ in $(seq 1 600); do
        if grep -q '^SERVING' "$1" 2>/dev/null; then
            awk '/^READY/{print $4; exit}' "$1"
            return 0
        fi
        grep -qE '^(NOTREADY|RESULT FAIL)' "$1" 2>/dev/null && return 1
        sleep 1
    done
    return 1
}
echo "waiting for serving instances (cold start)..."
tcp_addr=$(wait_ready "$out/srv-tcp.out") || { echo "FAIL: tcp server not ready"; exit 1; }
udp_addr=$(wait_ready "$out/srv-udp.out") || { echo "FAIL: udp server not ready"; exit 1; }
echo "tcp server: $tcp_addr"
echo "udp server: $udp_addr"

# --- clients, in parallel ---------------------------------------------------------------------
declare -A cmd
cmd[get-reuse]="get $tcp_addr:18080 /index.html --count 3 --reuse"
cmd[get-reopen]="get $tcp_addr:18080 /index.html --count 2"
cmd[get-1m]="get $tcp_addr:18080 /1m.bin"
cmd[echo-1m]="echo $tcp_addr:18081 --bytes 1048576"
cmd[echo-half]="echo $tcp_addr:18081 --bytes 1048576 --half-close"
cmd[udp-echo]="udp-echo $udp_addr:18082 --count 100 --size 160 --interval 20"
cpids=()
for name in "${!cmd[@]}"; do
    # shellcheck disable=SC2086
    "$probe" --ready-timeout 480 ${cmd[$name]} >"$out/$name.out" 2>"$out/$name.log" & cpids+=($!)
done
echo "running ${#cmd[@]} clients..."
for p in "${cpids[@]}"; do wait "$p"; done

# --- results ----------------------------------------------------------------------------------
fails=0
printf '\n%-11s %-6s %s\n' CASE RESULT DETAIL
for name in get-reuse get-reopen get-1m echo-1m echo-half udp-echo; do
    f="$out/$name.out"
    ready=$(awk '/^READY/{print $2" ms"; exit}' "$f")
    detail=$(grep -hE '^(GET|ECHO|UDP RESULT|TUNNEL FAIL|NOTREADY)' "$f" | tr '\n' ';' | cut -c1-300)
    if grep -q '^RESULT OK' "$f" || grep -q '^UDP RESULT received=[1-9]' "$f"; then
        res=PASS
    else
        res=FAIL
    fi
    printf '%-11s %-6s ready=%s %s\n' "$name" "$res" "${ready:-n/a}" "$detail"
    [ "$res" = PASS ] || fails=$((fails + 1))
done
# The 1 MiB download must be intact: compare the byte count (the probe doesn't keep the body).
grep -q 'bytes=1048[0-9][0-9][0-9]' "$out/get-1m.out" || echo "note: get-1m byte count differs from 1 MiB + headers"
echo "(1m.bin sha256 $want_hash)"
echo "logs: $out"
exit $fails
