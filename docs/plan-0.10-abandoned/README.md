> **ABANDONED 2026-11-20.** The Phase 0 gate failed: the only Lokinet 0.10 testnet relay does not answer (see testnet-status.md). The owner chose to switch to Lokinet 0.9.16 on mainnet. The current plan is in [../plan/](../plan/README.md). These files are kept for reference only.

# Implementation plan: Lokinet 0.10 embedded library for an Android app

Written 2026-11-20. Nothing in this folder has been implemented yet; these documents are the plan only.

## 1. Where we are

This tree is the embedded-only cut of Lokinet 0.10 (upstream `dev`, commit `50054886`, the libquic rewrite). What works today:

- `./contrib/android.sh` builds `liblokinet-android.so` for `arm64-v8a`, `armeabi-v7a` and `x86_64` (8–10 MB each, stripped, 16 KB page aligned).
- The public C++ API in `include/lokinet.hpp` (`lokinet::Lokinet`) can start an embedded client and open a UDP tunnel (`establish_udp`).

What does not work or does not exist:

| Gap | Why it matters for the app | Phase |
|-----|----------------------------|-------|
| No working TCP tunnel | HTTPS and the WebSocket can't reach the server | 3 |
| Never run on a device, no tests, no host build | Every change is blind | 0 |
| No JNI layer | Kotlin can't call the library | 5 |
| No logcat output, data directory defaults to the working directory, fixed UDP port 1091 | Fails or misbehaves inside an Android app | 4 |
| No reaction to Wi-Fi ↔ mobile switches | Connections hang for about a minute after a network change | 4 |
| Tunnels die with their session | The app's local port silently stops working | 3 |
| Build needs workarounds, carries dead full-mode code, hides warnings | Hard to maintain, hard to update dependencies | 1, 2, 7 |
| Server daemon needs the same TCP fix | The server side is built from upstream | 6 |

The full list of defects, with file and line, is in [00-findings.md](00-findings.md).

## 2. Goal

A library that the app can load to send **all** client→server traffic over Lokinet:

- TCP: REST, blobs and the Phoenix WebSocket to `https://<server>.loki:443`.
- UDP: call media to coturn at `<server>.loki:3478`.

"Done" means: a physical phone reaches the server daemon over the 0.10 testnet with both TCP and UDP, survives network switches, and the UDP echo median round trip is under about 300 ms.

## 3. Scope

In scope: this Lokinet tree, the patch set for the upstream server daemon, and the native (C++) half of the JNI layer.

Out of scope (covered by the app plan `~/.claude/plans/eventual-strolling-phoenix.md`): the Kotlin wrapper classes, OkHttp `Dns`/`SocketFactory`, the loopback UDP relay for WebRTC, server `compose.yaml`, nginx/coturn/LiveKit configuration.

## 4. Rules for every phase

1. **No git in this tree and no backups.** The pristine upstream clone at `~/AndroidStudioProjects/lokinet-upstream` (created in Phase 0) is the reference. If an edit goes wrong, copy the file back from there.
2. **Protocol changes must also apply to upstream.** The server daemon is built from the upstream clone plus our patch set. Until Phase 7, edits inside `llarp/` stay targeted: no mass reformatting, no file moves, no renames of existing symbols.
3. **One phase at a time.** A phase is finished only when every item in its verification checklist passes.
4. **Fail closed.** No change may add a path where traffic leaves the device outside Lokinet, or where a local tunnel port is reachable from other devices.
5. **Everything on the router loop.** All session, tunnel and socket state is touched only from the Lokinet event-loop thread. Public API functions hop onto the loop with `loop.call(...)`.

## 5. Phases

| # | File | Result | Depends on |
|---|------|--------|-----------|
| 0 | [01-phase0-baseline-and-test-tools.md](01-phase0-baseline-and-test-tools.md) | Upstream reference, host build, probe and loopback test tools, testnet check | — |
| 1 | [02-phase1-build-system.md](02-phase1-build-system.md) | Clean reproducible build, current toolchain and dependencies | 0 |
| 2 | [03-phase2-compiler-cleanup.md](03-phase2-compiler-cleanup.md) | Warning-free code, sanitizer builds | 1 |
| 3 | [04-phase3-tcp-tunnel.md](04-phase3-tcp-tunnel.md) | Working, safe TCP tunnel; stable local ports; `establish_tcp` | 0 (2 recommended) |
| 4 | [05-phase4-android-runtime.md](05-phase4-android-runtime.md) | Logging, storage, bootstrap, network changes, status, lifecycle | 3 |
| 5 | [06-phase5-jni-and-packaging.md](06-phase5-jni-and-packaging.md) | JNI layer, small `.so` with only JNI exports | 4 |
| 6 | [07-phase6-server-and-end-to-end.md](07-phase6-server-and-end-to-end.md) | Patched server daemon, device-to-server proof, measurements | 3, 4, 5 |
| 7 | [08-phase7-final-cleanup.md](08-phase7-final-cleanup.md) | Dead code removed, docs updated | 6 |

Phases 1 and 2 can be shortened if time is tight: the only hard requirement for Phase 3 is Phase 0. Phase 3 is the blocker for the app and should not wait on optional build polish.

Suggested order if the TCP tunnel is urgent: 0 → 3 → 6 (host only) → 1 → 2 → 4 → 5 → 6 (device) → 7.

## 6. Decision points (stop and decide with the owner)

| When | Condition | Options |
|------|-----------|---------|
| End of Phase 0 | The testnet bootstrap relay is unreachable or no paths build | Wait for upstream, find another 0.10 relay, or switch the whole effort to Lokinet 0.9.14 on mainnet |
| Phase 3, task 3.9 | libquic does not allow a stream to be opened before the tunnel connection is established | Queue accepted sockets until established (design given in the phase file) |
| Phase 4, task 4.5 | Rebinding after a network change is not possible without libquic changes | Fall back to "close all relay connections and rebuild" (design given) |
| End of Phase 6 | UDP echo median is above 300 ms, or TCP is unreliable under load | Fewer hops, TURN over TCP, or VpnService mode |

## 7. Risks

1. **The 0.10 testnet may be dead or very small.** The only bootstrap contact (`contrib/bootstrap/testnet.signed`) points at one relay, signed 2025-06-30. Phase 0 checks this first.
2. **There is no 0.10 mainnet.** `contrib/bootstrap/mainnet.signed` is in the 0.9 format, which 0.10 can't parse. On testnet, anonymity is weak. Nothing here changes that.
3. **Upstream is unfinished.** There are about 130 TODO/FIXME markers in `llarp/`, and the TCP tunnel was abandoned half-way. Phase 3 is real protocol work, and other unfinished paths may only appear under load in Phase 6.
4. **No version control.** A bad edit is undone by hand. A local-only `git init` with no remote would remove this risk without involving GitHub.
5. **Upstream may change the wire format** before a mainnet launch. The server and client are both built from commit `50054886` plus our patches, so they stay compatible with each other, but a later resync will need the patch set rebased.

## 8. Tracking progress

Each phase file ends with a verification checklist. Tick the boxes in the file itself as items pass, and add a dated line under "Log" at the bottom of the file for anything that deviated from the plan. Update `00-findings.md` when a finding is fixed (set its Status column) or when a new one is found.

## 9. Glossary

| Term | Meaning |
|------|---------|
| Embedded client | Lokinet running inside an app process with no TUN device. Built with `LOKINET_FULL=OFF`. |
| Full client / daemon | The `lokinet` program with a TUN device. Built from upstream. Used for the server. |
| Relay | A service node that forwards traffic. |
| Session | An end-to-end encrypted channel between two Lokinet addresses, carried over paths. |
| Path | A chain of relay hops from a client to a pivot relay. |
| RC (RelayContact) | Signed record describing a relay: key, address, expiry. Bootstrap files contain RCs. |
| CC (ClientContact) | Signed record a reachable client publishes so others can open a session to it. |
| Tunnel | A local `127.0.0.1` port that forwards TCP or UDP to a port on a remote `.loki` address. |
| Tunnelled QUIC | A QUIC connection carried inside session datagrams (traffic type `TUNNELED_QUIC`); each TCP connection is one QUIC stream. |
| Router loop | The single libevent thread that owns all Lokinet state (`Router::loop`). |
