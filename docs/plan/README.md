# Implementation plan: Lokinet 0.9.16 embedded library for an Android app

Version 2, written 2026-11-20. It replaces the 0.10 plan in [../plan-0.10-abandoned/](../plan-0.10-abandoned/README.md).

## 1. Why the plan changed

The first plan targeted Lokinet 0.10 (upstream `dev`). Its Phase 0 gate failed: the only 0.10 testnet relay does not answer, and there is no 0.10 mainnet (record: `../plan-0.10-abandoned/testnet-status.md`). The owner chose to switch to the maintained 0.9 line on the live mainnet.

The new gate was run before writing this plan, and **passed**:
- Upstream `stable` branch at `72902c93a` (2026-10-09) is release **0.9.16**. It has no git tag, but it is the source of the Debian/Ubuntu 0.9.16 packages.
- A host build of its embedded library (`liblokinet.so`, C API `include/lokinet.h`) joined mainnet in 63–100 s.
- Two separate embedded instances talked over mainnet. One served `127.0.0.1:18080` (`lokinet_inbound_stream`); the other opened `lokinet_outbound_stream("<addr>.loki:18080")`. An HTTP request reached the backend and `HTTP/1.0 200 OK` came back.
- The same run exposed the first defects (close not propagated, second stream fails); see [00-findings.md](00-findings.md).

## 2. Goal

A library the app loads to send all client→server traffic over Lokinet mainnet:
- TCP: REST, blobs and the WebSocket to `<server>.loki:443`, through one stream tunnel per server port.
- UDP: call media to coturn at `<server>.loki:3478`, through the UDP flow API.
- Both are reached through a separate GPLv3 helper process. The app never links Lokinet (licence separation; contract in `the app's `HELPER_CONTRACT.md``).

**Done** means:
- A physical phone reaches the app's server (running a patched 0.9.16 daemon as a SNApp) with both TCP and UDP.
- It survives network switches.
- It starts in reasonable time on a warm start.
- The UDP echo median round trip is under about 300 ms.

## 3. Scope

In scope:
- This tree: the 0.9.16 embedded library stripped for Android.
- The patch set for the server daemon.
- The native half of the JNI layer.
- The test tools.

Out of scope, covered by the app plan `~/.claude/plans/eventual-strolling-phoenix.md`:
- The Kotlin wrapper.
- OkHttp `Dns`/`SocketFactory`.
- The UDP relay for WebRTC.
- Server `compose.yaml`, nginx, coturn and LiveKit configuration.

## 4. Rules for every phase

1. **No git in this tree, no backups.** The reference checkout `~/AndroidStudioProjects/lokinet-upstream-0.9.16` (a git worktree of `lokinet-upstream` at `72902c93a`) is the baseline. Undo a bad edit by copying the file back from there.
2. **Protocol changes must also apply to the server daemon.** The server is built from the reference checkout plus `contrib/make-patches.sh` output. Edits in `llarp/` stay targeted until Phase 7.
3. **One phase at a time.** A phase ends only when its checklist passes.
4. **Fail closed.** Local tunnel ports bind to `127.0.0.1` only, and inbound streams are default-deny on the server.
5. **Threading.** All router state is touched only on the Lokinet event loop. C API functions marshal onto it with `CallSafe`, as the existing ones do.
6. **Record as you go.** Every step goes into [../../progress.md](../../progress.md). New defects go into `00-findings.md`.

## 5. Phases

| # | File | Result |
|---|------|--------|
| 0 | [01-phase0-baseline.md](01-phase0-baseline.md) | Reference checkout, tree re-stripped from 0.9.16, host build, probe tool, mainnet gate (passed) |
| 1 | [02-phase1-build-system.md](02-phase1-build-system.md) | Android build of `liblokinet.so` for 3 ABIs, host-tooling fixes made permanent, dependencies updated |
| 2 | [03-phase2-compiler-cleanup.md](03-phase2-compiler-cleanup.md) | Warning-free code with warnings as errors; sanitizer runs |
| 3 | [04-phase3-stream-tunnel.md](04-phase3-stream-tunnel.md) | Correct close/half-close, reusable tunnels, inbound allow-list, loopback-only listeners |
| 4 | [05-phase4-android-runtime.md](05-phase4-android-runtime.md) | Data directory and node-database persistence (warm start), logcat, network changes, status, two contexts |
| 5 | [06-phase5-jni-and-packaging.md](06-phase5-jni-and-packaging.md) | **Changed 2026-11-20:** standalone GPLv3 helper executable `liblokinet_helper.so` (JSON-lines pipe, loopback tunnels) per the app's `HELPER_CONTRACT.md`, instead of a JNI library |
| 6 | [07-phase6-server-and-end-to-end.md](07-phase6-server-and-end-to-end.md) | Patched 0.9.16 daemon as a SNApp, device-to-server proof, measurements, go/no-go |
| 7 | [08-phase7-final-cleanup.md](08-phase7-final-cleanup.md) | Dead code removed, licences, docs |

Phase 3 is the most important for the app. It needs only Phase 0 and a host build, so it may be done before Phases 1–2 if time is short.

## 6. Decision points

| When | Condition | Options |
|------|-----------|---------|
| Phase 1 | 0.9.16 can't be built with NDK r30 | Pin NDK r26 (the 0.9.14 attempt needed it), or fix the code (preferred if small) |
| Phase 4 | Warm start is still slow (over about 20 s) after node-database persistence | Keep the app's Lokinet context alive in the existing always-on service; show a "connecting" state |
| End of Phase 6 | UDP median over 300 ms, or TCP unreliable | Fewer hops, TURN over TCP, or VpnService mode |

## 7. Risks

1. **0.9 is the old architecture** (libuv, iwp links, oxenmq). Upstream's active work is in 0.10, so fixes here may never be upstreamed, and a future 0.10 mainnet would mean another migration.
2. **Old pinned dependencies.** 0.9.16 pins 2022 versions of OpenSSL, unbound, curl, libsodium, zmq and libuv. Updating them is Phase 1 work and may expose API changes.
3. **Path building is flaky.** The gate run showed many path-build timeouts and "no first hop candidate" warnings before becoming ready.
4. **No version control in the tree.** Undo by hand or from the reference checkout.

## 8. Glossary

| Term | Meaning |
|------|---------|
| Embedded context | `struct lokinet_context`: Lokinet inside an app process with no TUN device (`lokinet_shared.cpp`) |
| Daemon | `daemon/lokinet` with a TUN device; used for the server |
| SNApp | A Lokinet hidden service with a stable `.loki` address (from a persistent key file) |
| Service node / router | A relay (`.snode`) |
| Introset | The signed record a `.loki` endpoint publishes so others can reach it |
| Stream tunnel | `lokinet_outbound_stream`: a `127.0.0.1` TCP port; each TCP connection to it becomes one QUIC stream to the remote (`llarp/quic/tunnel.cpp`) |
| UDP flow | `lokinet_udp_*`: datagrams to/from a remote `.loki:port`, delivered by callbacks |
| ONS | Oxen Name System, which maps names such as `foo.loki` to addresses |
