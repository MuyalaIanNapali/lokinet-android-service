# Phase 6: Patched server daemon and end-to-end proof

## Goal
Real traffic flows from a phone, through the 0.10 testnet, to services behind a Lokinet daemon: HTTPS over the TCP tunnel and UDP to an echo server and to coturn. Latency and throughput are measured, and a go/no-go decision is made for the app work.

## Prerequisites
- Phase 3 patch set in `patches/` (host part of this phase needs only Phase 0 + 3).
- Phase 4 and 5 for the device part.
- A Linux server (or VM) with a public UDP-reachable address is **not** required: the daemon is a client of the network and only makes outbound connections. It does need root (or `CAP_NET_ADMIN`) for the TUN device.
- The testnet gate from Phase 0 passed.

## Out of scope
- Production deployment (`server/compose.yaml`, real nginx/coturn/LiveKit configuration): app plan, Phase 1.
- The app's Kotlin networking code.

## Deliverables
| Path | What |
|------|------|
| `contrib/build-daemon.sh` | Applies the patch set to a copy of upstream and builds the daemon |
| `contrib/server/lokinet.ini` | Reference daemon configuration |
| `contrib/server/README.md` | How to run the test server |
| `tools/e2e.sh` | Runs the host end-to-end checks and prints a results table |
| `docs/plan/e2e-results.md` | Dated measurements and the go/no-go outcome |

---

## Task 6.1: Build the patched daemon

`contrib/build-daemon.sh`:
1. `rsync -a --delete ~/AndroidStudioProjects/lokinet-upstream/ ~/AndroidStudioProjects/lokinet-daemon-build/src/` (work on a copy; the reference clone stays pristine).
2. `patch -p1 -d src < patches/0001-lokinet-android.patch` and `patch -p1 -d src < contrib/upstream-cmake.patch`. Fail on any reject.
3. Port the build fixes this tree needed that also affect a Linux static build (GMP mirror; they are listed in `external/LOCAL-CHANGES.md`). The Android-only ones don't apply.
4. Configure: `cmake -S src -B build -DBUILD_STATIC_DEPS=ON -DSTATIC_LINK=ON -DLOKINET_FULL=ON -DLOKINET_DAEMON=ON -DLOKINET_NATIVE_BUILD=OFF -DWITH_SYSTEMD=OFF -DWITH_LTO=OFF -DLOKINET_TESTS=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_POLICY_VERSION_MINIMUM=3.5`.
5. `cmake --build build --target lokinet -j`.
6. Output: `build/daemon/lokinet` (plus `lokinet-vpn` if built). Print its version line.

Expected trouble: the full static build pulls in unbound, expat, zmq, sqlite and oxen-mq. A build attempt of 0.9.14 on this machine hit host tool issues (automake version, missing `yacc` for unbound). Install `bison`/`byacc`, `autoconf`, `automake`, `libtool` first. If the static build can't be made to work in reasonable time, build inside a `debian:trixie` (or `ubuntu:24.04`) container, using distro packages where upstream's CMake accepts them (`BUILD_STATIC_DEPS=OFF` with `libunbound-dev`, `libzmq3-dev`, `libsqlite3-dev`, `libsodium-dev`, `libevent-dev`, `libgnutls28-dev`, `libngtcp2-dev` if new enough, `pkg-config`). Record which route was used.

Check that the patch compiles in full mode, in particular:
- `Router::tcp_tunnel_target_for` full-client branch using the TUN address.
- The UDP move into `TunnelManager` did not change the full-client UDP path (raw UDP via TUN).
- `handlers/tun.cpp` and anything else that called `Session::map_tcp_remote_port` or `setup_udp_mapping` (removed or moved in Phase 3): `grep -rn "map_tcp_remote_port\|setup_udp_mapping" src/llarp src/daemon`.

## Task 6.2: Daemon configuration

`contrib/server/lokinet.ini` (reference; adjust option names against `lokinet -g` output from the built binary, which generates a commented default config):

```ini
[router]
netid=testnet            ; use the value NetID::TESTNET prints (config.cpp:113)
data-dir=/var/lib/lokinet

[network]
keyfile=/var/lib/lokinet/server.private   ; stable .loki address
reachable=true                            ; publish our ClientContact
ifname=lokitun0
ifaddr=10.77.0.1/16                       ; fixed, so services can bind to it
tcp-tunnel-ports=443                      ; add 8443 etc. only when needed
; tcp-tunnel-target defaults to the tun address (10.77.0.1)

[paths]
; filled in from the hop-count measurements in task 6.6
; inbound-hops=2

[dns]
; keep defaults; the server does not need .loki resolution for the test

[logging]
type=print
level=info
```

Notes:
- First start generates `server.private`; back it up. The address is printed at start-up and is also `status`'s `local_address`. Losing the key file changes the server's address, and the app pins that address.
- File permissions: key file `0600`, owned by the daemon user.
- Run as: `sudo ./lokinet /etc/lokinet/lokinet.ini`, or a systemd unit with `AmbientCapabilities=CAP_NET_ADMIN` and a dedicated user (write the unit into `contrib/server/README.md`).
- Firewall on the server: allow outbound UDP; no inbound ports are needed for Lokinet itself. On the TUN interface, allow inbound UDP 3478 (and the echo test port) and nothing else; TCP arrives through the tunnel and connects locally from the daemon to `10.77.0.1:443`, so it needs no TUN-inbound rule.
- UDP from embedded clients arrives as raw UDP packets on the TUN device with a source address from the daemon's mapped range (each remote client gets a local address). Services reply to that address and the daemon routes the reply back into the session. Confirm this by packet capture on `lokitun0` in task 6.4.

## Task 6.3: Test services on the server

1. `tools/echo-server.py --udp 7000 --tcp 7001 --bind 10.77.0.1` (add `7001` to `tcp-tunnel-ports` for the test).
2. nginx: `listen 10.77.0.1:443 ssl;` with a self-signed certificate whose subject alternative name is the server's `.loki` name; one location serving a 1 KiB file, one a 50 MiB file, one WebSocket echo endpoint (or use a small Python `websockets` echo server behind it).
3. coturn: `listening-ip=10.77.0.1`, `listening-port=3478`, long-term credentials with a static test user, `relay-ip` set to the host's own address, no TLS for the test.

## Task 6.4: Host end-to-end (`tools/e2e.sh`)

Run from a different machine or network than the server where possible (so the path really goes through relays).

| # | Check | Command | Pass condition |
|---|-------|---------|----------------|
| 1 | Connect | `lokinet-probe connect` | connected within 60 s |
| 2 | UDP echo | `lokinet-probe udp-echo <srv>.loki 7000 --count 200 --size 160 --interval 20` | loss under 2 %, stats printed |
| 3 | UDP large | same with `--size 1200` | loss under 2 % (verifies MTU handling; see `suggested_mtu`, finding B8) |
| 4 | TCP echo small | `lokinet-probe tcp-echo <srv>.loki 7001 --bytes 4096` | content matches |
| 5 | TCP echo large | `--bytes 52428800` | content matches; throughput printed |
| 6 | Port not allowed | `lokinet-probe tcp-echo <srv>.loki 22 --bytes 16` | fails promptly with "port not allowed" (code 1) |
| 7 | HTTPS | `lokinet-probe tcp-get --tls --host <srv>.loki <srv>.loki 443 /small` | HTTP 200 |
| 8 | HTTPS download | `/big` (50 MiB) via `curl --connect-to` against the local port | SHA-256 matches |
| 9 | HTTP keep-alive | 100 sequential requests on one connection (`curl` with multiple URLs) | all 200 |
| 10 | Parallel | 16 parallel downloads of a 4 MiB file | all complete |
| 11 | WebSocket | `websocat` (or a Python client) through the local port; echo 1000 messages; then idle 5 minutes; echo again | no disconnect |
| 12 | TURN | `turnutils_uclient -u test -w test -p <local udp port> 127.0.0.1` through an `establish_udp` tunnel to 3478 | allocation succeeds, packets relayed |
| 13 | Two UDP flows | two `udp-echo` runs at once from different local source ports to the same tunnel | server sees two different source ports (tcpdump on `lokitun0`) |
| 14 | Session expiry | open a TCP tunnel, wait 120 s idle (longer than `SESSION_TIMEOUT` 30 s), then `tcp-echo` on the **same** local port | works (session re-established on demand) |
| 15 | Server restart | restart the daemon during `hold`; then `tcp-echo` on the same local port | works within 60 s |
| 16 | Client network change | `network_changed` (host route switch) during a download | download fails or stalls, a retry on the same port succeeds within 15 s |

For every failure, capture client and server logs at `debug` for the `session`, `ev-tcp`, `liblokinet` categories, and add a finding to `00-findings.md` before fixing. Fixes go through Phase 3's files and the patch set is regenerated; the daemon is rebuilt each time (`contrib/build-daemon.sh`).

## Task 6.5: Device end-to-end

Repeat on the emulator, then on a real phone on Wi-Fi and on mobile data:
- With the native probe over adb (`contrib/android-run.sh`): checks 1–8 and 14.
- With the instrumented tests from Phase 5 (`tcpTunnel`, `udpTunnel` with the server address as an instrumentation argument).
- A minimal OkHttp check inside the instrumented test, to prove the path the app will use: an `OkHttpClient` with a `Dns` that maps the `.loki` host to `127.0.0.1` and a `SocketFactory` that connects to the tunnel's local port, trusting the test certificate; GET `/small` returns 200. (This is test code only; the production classes belong to the app plan.)
- Real-device network switch: start a 50 MiB download on Wi-Fi, turn Wi-Fi off; after the app-side connectivity callback (in the test: a manual `nativeNetworkChanged`) a new request succeeds. Record the time.
- Mobile carriers: some block or throttle unknown UDP. If the phone can't connect on mobile data but can on Wi-Fi, record the carrier and the relay ports involved; this is a deployment risk to raise with the owner.

## Task 6.6: Measurements

Fill this table in `docs/plan/e2e-results.md` for each configuration. Run each measurement three times at different times of day; report the median of the three medians.

Configurations: `[paths] client-hops` ∈ {default, 2, 3, 4} on the client × `inbound-hops` ∈ {default, 1, 2} on the server (only combinations the options allow; read their valid ranges in `config.cpp:1394–1470`).

| Metric | How |
|--------|-----|
| Time to `CONNECTED`, cold (empty data dir) | probe `connect` |
| Time to `CONNECTED`, warm (stored RCs) | second run |
| Time from `establish_*` call to callback (session set-up) | probe prints it |
| UDP echo RTT: min / median / p95 / max, loss | check 2 |
| UDP jitter (mean absolute difference of consecutive RTTs) | from the same samples |
| TCP time to first byte for `/small` | check 7 |
| TCP throughput, 50 MiB down and up | checks 5 and 8 |
| Idle traffic per hour with one tunnel open | counters on the client |
| Reconnect time after network change | check 16 |
| Client CPU during a 1 Mbit/s UDP stream (call-like load) | `top` on device |
| Memory (RSS) idle and under load | `/proc/<pid>/status` |

Also record, per run: date and time, number of relays known, client network type, and the relay count on the testnet (a tiny testnet means paths reuse the same relays and the numbers flatter or mislead; say so in the results).

MTU: with the UDP large test, find the largest datagram size that passes without loss, and compare with `suggested_mtu = 1200` (`lokinet.cpp:107`). If the real limit is lower, fix the constant (or compute it) and note it for the app's WebRTC configuration.

## Task 6.7: Soak

- 2 hours: one WebSocket open with a ping every 25 s, a 1 KiB GET every 60 s, one 20-minute UDP stream at 50 packets/s in the middle.
- Server daemon restart at 60 minutes; client network switch at 90 minutes.
- Pass: no client crash, no descriptor or memory growth trend (sample RSS and `/proc/<pid>/fd` count every minute; slope near zero after warm-up), every interruption recovers without restarting the client.
- Run once on host under ASan, once on a real device.

## Task 6.8: Go/no-go

Criteria (from the app plan):
1. TCP and UDP both work from a physical device. 
2. UDP echo median RTT under about 300 ms at the chosen hop counts.
3. Soak passes.

Write the outcome and the chosen hop settings at the top of `docs/plan/e2e-results.md`.

If a criterion fails, stop and present the measurements with these options:
- Fewer hops (state the anonymity cost plainly).
- 1:1 call media over TURN-TCP through the TCP tunnel (worse jitter).
- VpnService mode with a full client on the phone (conflicts with the user's own VPN; previously rejected).
- Lokinet 0.9.14 on mainnet (different API, larger network; a separate effort).

## Verification checklist
- [ ] `contrib/build-daemon.sh` produces a daemon from upstream + patch set with no rejects.
- [ ] Daemon starts on testnet with a fixed key file; its `.loki` address is recorded in `contrib/server/README.md` (test address, not production).
- [ ] Host checks 1–16 pass, or each failure has a finding and a decision.
- [ ] Device checks pass on emulator, Wi-Fi and mobile data.
- [ ] OkHttp-through-tunnel test passes.
- [ ] Measurement table complete for at least the default configuration and one alternative.
- [ ] Soak passes on host (ASan) and on a device.
- [ ] Go/no-go written down.

## Exit criteria
A recorded "go" with chosen hop settings, or a recorded decision on the fallback.

## Risks and fallbacks
| Risk | Fallback |
|------|----------|
| The daemon won't build statically on this host | Container build with distro packages (task 6.1) |
| Testnet too small or unstable for meaningful numbers | Report functional results only; mark latency numbers as indicative; ask upstream about testnet status |
| The full client's handling of UDP from embedded clients is itself unfinished upstream | It becomes Phase 3-style protocol work in `handlers/tun.cpp` (upstream file, not in this tree): fix in the daemon build copy, add to the patch set, and record in findings |
| Published ClientContact for the server is not found by clients (`find_cc` path; there is a `FIXME` in `link_manager.cpp:436` about client-to-client CC handling) | Investigate with debug logs on both sides; this would block everything and must be raised immediately |
| Throughput through tunnelled QUIC is very low | Tune the tunnel endpoint (packet size, flow-control windows via libquic options), measure again; large blob uploads may need chunking at the app level |

## Log
(dated notes go here)
