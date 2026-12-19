# Phase 6: Patched server daemon and end-to-end proof

## Goal
A phone reaches services behind a Lokinet 0.9.16 daemon running as a SNApp: HTTPS over a stream tunnel, and UDP to an echo server and to coturn. Latency, throughput and start-up are measured, and go/no-go is decided.

## Prerequisites
- Phase 3 for the patch set: close/half-close and the `quic-listen` option.
- Phases 4 and 5 for the device part.

## Tasks

### 6.1 Build the patched daemon (`contrib/build-daemon.sh`)
1. `rsync` the reference checkout to `~/AndroidStudioProjects/lokinet-daemon-build/src`, then apply `patches/0001-lokinet-android.patch` and `contrib/upstream-cmake.patch`.
2. Configure with:
   ```
   -DBUILD_STATIC_DEPS=ON -DBUILD_DAEMON=ON -DBUILD_LIBLOKINET=OFF -DWITH_BOOTSTRAP=ON
   -DNATIVE_BUILD=OFF -DWITH_SYSTEMD=OFF
   ```
   plus the host fixes from Phase 1. (Phase 0 already proved an unpatched daemon builds on this host.)
3. Output: `daemon/lokinet`, `lokinet-vpn`, `lokinet-bootstrap`.

### 6.2 Daemon configuration (`contrib/server/lokinet.ini`)
```ini
[router]
data-dir=/var/lib/lokinet

[network]
keyfile=/var/lib/lokinet/snapp.private   ; stable .loki address
ifname=lokitun0
ifaddr=10.67.0.1/16
quic-listen=443                          ; from Phase 3.4: TCP stream tunnels to 127.0.0.1:443
quic-listen=8443=127.0.0.1:8443          ; example of explicit target

[dns]
bind=127.3.2.1:53

[logging]
type=print
level=info
```
- Check every option name against `lokinet --gen` output of the built binary.
- Run as root, or with `CAP_NET_ADMIN`.
- Record the SNApp address.
- Back up the key file. The app pins this address.
- UDP: the daemon delivers UDP from embedded clients as IP packets on the TUN device, so coturn listens on the TUN address (`10.67.0.1:3478`). Confirm with a capture on `lokitun0`.

### 6.3 Test services
- `tools/echo-server.py --tcp 7001 --udp 7000 --bind 10.67.0.1`, plus a `quic-listen` entry for 7001.
- nginx on `127.0.0.1:443` with a self-signed certificate for the `.loki` name, serving `/small`, `/big` (50 MiB) and a WebSocket echo.
- coturn on `10.67.0.1:3478` with a static test user.

### 6.4 Host end-to-end (`tools/e2e.sh`, using `lokinet-probe` as the client)
| # | Check | Pass |
|---|-------|------|
| 1 | `connect` | ready (record time, cold and warm) |
| 2 | `get <snapp>:443 /small --tls` via `curl --connect-to` the local port | 200 |
| 3 | `/big` | hash matches; record throughput |
| 4 | 100 keep-alive requests on one connection | all 200 |
| 5 | 16 parallel downloads | all complete |
| 6 | WebSocket echo 1000 messages, idle 5 min, echo again | no disconnect |
| 7 | Port not in `quic-listen` | refused promptly |
| 8 | `udp-echo <snapp>:7000 --count 200 --size 160 --interval 20` | loss under 2 %; RTT stats |
| 9 | same with `--size 1200` | loss under 2 % (MTU) |
| 10 | TURN allocation with `turnutils_uclient` through a UDP relay (needs the Phase 5/app relay, or a small relay in the probe) | relayed |
| 11 | Restart the daemon during `hold`, then a new request on the same local port | works within 60 s |
| 12 | `lokinet_network_changed` during a download, then a retry on the same port | works within 15 s |

### 6.5 Device end-to-end
Repeat checks 1–3 and 8 on the emulator, on Wi-Fi and on mobile data, with the probe over adb and with the Phase 5 instrumented tests. Include an OkHttp GET through the tunnel port. Record carriers that block UDP.

### 6.6 Measurements (`docs/plan/e2e-results.md`)
Measure each item 3 times at different times of day, and report the median:
- cold and warm start;
- stream set-up time;
- TCP time to first byte and throughput (both directions);
- UDP RTT min / median / p95, jitter and loss;
- reconnect time after a network change;
- idle traffic per hour;
- CPU at a 1 Mbit/s UDP stream;
- RSS.

Also check whether 0.9 lets the client choose path length (`[network] hops`, `paths` exist in 0.9). Measure the default and at least one shorter setting.

### 6.7 Soak
Run for 2 hours: WebSocket ping every 25 s, a GET every 60 s, a 20-minute UDP stream, a daemon restart at 60 minutes and a network switch at 90 minutes. Pass if there is no crash, no fd or RSS growth trend, and full recovery. Run on host under ASan and on a device.

### 6.8 Go/no-go
Go requires:
- TCP and UDP both work from a physical device;
- UDP median RTT under about 300 ms;
- the soak passes.

Otherwise present the measurements and options: fewer hops, TURN-TCP, or VpnService mode.

### 6.9 Remaining work (added 2026-11-26)
Everything still open after the G32–G46 fixes, so none of it is dropped. Each item lands in
`progress.md` and, for results, in `e2e-results.md`; Phase 7 starts only when all are closed or
the owner has decided to defer one in writing (in `go-no-go.md`).

| # | Item | How | Done when |
|---|---|---|---|
| R1 | (host done 2026-11-26: idle 11.5/9.6 MB/h before G47, 6.5-7.2/6.0-6.9 after; 1 Mbit/s UDP 17-23 % of a core; phone open) Measurements: idle traffic per hour, CPU at a 1 Mbit/s UDP stream (6.6) | Host helper and probe in their own container (own netns counters), idle 15 min with one open tunnel and one open idle connection; `udp-echo` 1200 B every 10 ms; then the same on the phone | Numbers in `e2e-results.md` for host and phone |
| R2 | (PASS 2026-11-26: RSS +1 %, fds +1, recovery 1 min) Host release soak, 2 h (6.7), rerun after soak 2 failed its RSS check | `tools/soak.py` on the release helper | No crash, no RSS/fd growth trend, full recovery |
| R3 | (done 2026-11-26 and 2026-12-19: throttle reproduced, triggered by a sustained UDP stream; finding G49) Storm-free run on the owner's Wi-Fi, tethering off | Run R2 on that Wi-Fi with a ping watchdog; the Wi-Fi throttled the laptop while Lokinet ran, likely because of G46 (fixed) | 2 h without the throttle, or the throttle reproduced and described |
| R4 | (PASS 2026-11-26: 1000 + 1000 echoes, 300 s idle, no disconnect) Check 6: WebSocket echo, 1000 messages, idle 5 min, echo again | Add a WebSocket echo to the test SNApp (`contrib/server/`), client through the helper tunnel | No disconnect, all messages echoed |
| R5 | (PASS 2026-11-26: allocation through the helper relay, 18/20 relayed back, RTT ~660 ms) Check 10: TURN allocation through the helper's UDP relay | Add coturn to the test SNApp; `turnutils_uclient` (or a minimal TURN client) through the relay | Allocation succeeds and relayed data comes back |
| R6 | (fixed 2026-11-26: keepalives every 5.00 s on quiet links; regression clean) G40: the 5 s link keepalive never fires (loop time vs epoch) | Fix `Session::ShouldPing`; check pings in a quiet-link run (`g43-force`-style) | Pings seen every 5 s on a quiet link; regression clean |
| R7 | (done 2026-11-26: (a) fixed + simulated-suspend test, (b) accepted with reason) G41: latency sample across a suspend; wall time read once at start | Fix or document per part (a)/(b); simulated clock jump test | Fixed with a test, or recorded as accepted with reason |
| R8 | (PASS 2026-11-26: 42 min unplugged, suspended; GET 10 s after wake, helper alive) Phone deep sleep | Phone unplugged, screen off, idle ≥ 30 min (Doze), helper running; then a GET | Recovers within the warm-start budget; time recorded |
| R9 | (done 2026-12-19: A35 idle < 1 % in 42 min; Redmi estimate 9.86 mAh / 27 min for idle + 10 min call; CPU halved by inline work (G48); call stream loss 37 % in that run, open) CPU and battery on the phone (incl. G48: 98 % of a core at 1 Mbit/s UDP; profile with simpleperf) | `dumpsys batterystats` / per-uid CPU over 30 min idle and 10 min of calls-like UDP, unplugged | Numbers in `e2e-results.md` |
| R10 | (decided and applied 2026-12-19: 2/2; median ~0.5 s on this network) 2/2 hops decision (go-no-go options 1–5) | Owner decides; then apply the config and rerun the latency rows | Decision recorded in `go-no-go.md` |
| R12 | (done 2026-12-19: explore every 60 s once the nodedb is full; client no longer publishes its introset (server pushes still arrive, 30/30 over 30 min); idle ~5.5 MB/h each way, was 11.5 / 9.6; the rest is path maintenance) G47: idle traffic ~11.5 MB/h down + 9.6 MB/h up per client (R1) | Break the idle traffic down by source (own introset publish, path builds and latency probes, outbound-session paths, DHT/RC refresh); try `[network] reachable=false` and fewer `paths` (min 3) for the helper, and check that server-pushed messages still reach an idle client across path rotations | Idle traffic reduced, or each part justified; server push to an idle client still works |
| R11 | Phase 7 | `08-phase7-final-cleanup.md` | Its checklist passes |

## Verification checklist
- [x] Daemon builds from reference plus patches with no rejects
- [x] SNApp runs with a fixed address
- [x] Host checks 1–12 (6 WebSocket and 10 TURN passed 2026-11-26 through the helper)
- [x] Device checks (Wi-Fi incl. UDP; mobile data 2026-11-26: e2e 20/21, UDP 0–0.5 % loss, Wi-Fi/mobile switches 11–48 s)
- [ ] Measurements (idle traffic and CPU: R1; battery: R9)
- [x] Soak: ASan (host) and phone passed 2026-11-24/25; host release soak passed 2026-11-26 (R2)
- [x] Go/no-go written (see go-no-go.md; latency criterion not met, decision R10)
- [ ] Remaining work 6.9 (R1–R10, R12) closed or deferred in writing

## Log
