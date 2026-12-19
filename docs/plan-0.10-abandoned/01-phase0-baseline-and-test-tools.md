# Phase 0: Baseline, host build and test tools

## Goal
Be able to change code and know within minutes whether it still works, without a phone. Find out whether the 0.10 testnet is usable at all before investing in anything else.

## Prerequisites
- This tree builds for Android (`./contrib/android.sh`), as it does today.
- Host: Linux x86_64 with `cmake`, `make`, `gcc` or `clang` with C++20, `pkg-config`, `git` (for the upstream clone only), `patch`, `curl`, internet access.

## Out of scope
- No change to `llarp/` behaviour.
- No Android device work (that is Phase 4 and 6).

## Deliverables
| Path | What |
|------|------|
| `~/AndroidStudioProjects/lokinet-upstream/` | Pristine upstream clone at `50054886`, with submodules |
| `contrib/make-patches.sh` | Generates the patch set for the server daemon |
| `contrib/host.sh` | Linux build of the embedded library and tools |
| `tools/CMakeLists.txt` | Builds the tools below for host and Android |
| `tools/lokinet-probe.cpp` | Command-line client for manual and scripted checks |
| `tools/tunnel-loopback-test.cpp` | Offline test of the TCP splice code |
| `tools/echo-server.py` | UDP and TCP echo server used as the remote side |
| `docs/plan/testnet-status.md` | Dated record of what the testnet check found |

---

## Task 0.1: Create the upstream reference clone

Why: it is the diff baseline for the patch set, the source of the server daemon (Phase 6), and the only way to restore a file here.

Steps:
1. `git clone https://github.com/oxen-io/lokinet.git ~/AndroidStudioProjects/lokinet-upstream`
2. `git -C ~/AndroidStudioProjects/lokinet-upstream checkout 50054886`
3. `git -C ~/AndroidStudioProjects/lokinet-upstream submodule update --init --recursive`
4. Confirm the baseline matches: `diff -rq ~/AndroidStudioProjects/lokinet-upstream/llarp ~/AndroidStudioProjects/lokinet/llarp`. Expected output: only "Only in upstream" lines for `apple`, `win32`, `simulation` and `lokinet_shared.cpp`. Any "differ" line means this tree has already drifted; record it in the Log section.
5. Make the clone read-only as a reminder: `chmod -R a-w ~/AndroidStudioProjects/lokinet-upstream/llarp ~/AndroidStudioProjects/lokinet-upstream/include`.

Note: this clone has a `.git` directory. That is fine: the "no git" decision applies to the working tree at `~/AndroidStudioProjects/lokinet`.

## Task 0.2: `contrib/make-patches.sh`

Purpose: produce the patches that Phase 6 applies to the upstream clone to build the server daemon.

Behaviour:
- Inputs: `LOKINET_UPSTREAM` (default `~/AndroidStudioProjects/lokinet-upstream`), `OUT` (default `patches/`).
- For every file under `llarp/` and `include/` in this tree: if the same path exists upstream and differs, add it to the diff. If it does not exist upstream (a new file we added), add it as a new-file diff.
- Files that exist upstream but not here (deleted in the strip or in Phase 7) are **not** emitted as deletions; the daemon still needs them.
- Exclude `llarp/CMakeLists.txt` by default (this tree's copy will diverge in Phase 7); new source files that the daemon needs are listed in a second, hand-maintained file `contrib/upstream-cmake.patch` instead.
- Output: one file `0001-lokinet-android.patch` in unified format with `a/` and `b/` prefixes so `patch -p1` or `git apply` works, plus `SERIES` listing the files and the tree's content hash.
- Exit status: 0 with "no differences" when nothing changed.

Implementation sketch: loop over `find llarp include -type f`, call `diff -u --label a/$f --label b/$f "$LOKINET_UPSTREAM/$f" "$f"` (or `/dev/null` for new files), concatenate.

Check: `./contrib/make-patches.sh` right after 0.1 prints "no differences" and writes an empty series.

## Task 0.3: `contrib/host.sh`

Purpose: build the same embedded library natively so it can run under sanitizers and debuggers.

Behaviour:
- Usage: `contrib/host.sh [release|debug|asan]`, build directory `build-host/<variant>`.
- CMake arguments common to all variants: `-DBUILD_STATIC_DEPS=ON -DSTATIC_LINK=ON -DBUILD_SHARED_LIBS=OFF -DLOKINET_NATIVE_BUILD=OFF -DWITH_LTO=OFF -DLOKINET_BUILD_TOOLS=ON -DFORCE_OXENC_SUBMODULE=ON -DFORCE_FMT_SUBMODULE=ON -DFORCE_SPDLOG_SUBMODULE=ON -DFORCE_NLOHMANN_SUBMODULE=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5` (the last one until Phase 1 removes the need).
- `release`: `-DCMAKE_BUILD_TYPE=Release`.
- `debug`: `-DCMAKE_BUILD_TYPE=Debug`.
- `asan`: `-DCMAKE_BUILD_TYPE=Debug -DLOKINET_XSAN=address,undefined` (the option already exists in `CMakeLists.txt` and appends to the Debug flags).

Changes needed in `CMakeLists.txt` to make the host build work:
- The top-level file currently adds `android/` only when `ANDROID` is set; no change needed there.
- Add `option(LOKINET_BUILD_TOOLS "build test tools" OFF)` and `if(LOKINET_BUILD_TOOLS) add_subdirectory(tools) endif()`.
- Host x86 builds without `LOKINET_NATIVE_BUILD` add `-march=nocona -mtune=haswell -mfpmath=sse`; keep.
- `find_package(PkgConfig REQUIRED)` stays (harmless with static deps).

Known risk: the host static build of gnutls and friends has only been exercised through the Android path. Expect one or two fixes of the kind already made for Android (tool paths, PIC).

Check: `contrib/host.sh debug` finishes and produces `build-host/debug/llarp/liblokinet.a` and the tools.

## Task 0.4: `tools/lokinet-probe`

A single program with subcommands. It links `liblokinet` and uses only the public API in `include/lokinet.hpp`, so it also documents how the API is meant to be used.

Common options:
- `--network testnet|mainnet` (default `testnet`)
- `--data-dir DIR` (default: a fresh temporary directory, removed on exit)
- `--config FILE` extra ini text merged into the config
- `--log-level LEVEL` (default `info`), logs to stderr
- `--timeout SECONDS` (default 120) overall limit; exit code 2 on timeout

Subcommands:
| Subcommand | Does | Output |
|-----------|------|--------|
| `connect` | Starts the client, waits for `on_connected` | `connected in <ms> ms` |
| `udp-echo ADDR.loki PORT [--count N] [--size BYTES] [--interval MS]` | `establish_udp`, sends N datagrams to `127.0.0.1:<local_port>`, matches replies by sequence number | per-packet RTT, then min / median / p95 / max and loss % |
| `tcp-echo ADDR.loki PORT [--bytes N]` | `establish_tcp`, sends N random bytes, reads them back, compares | throughput, time to first byte, pass/fail on content |
| `tcp-get ADDR.loki PORT [--tls] [--host NAME] PATH` | Plain HTTP GET over the tunnel; with `--tls`, shells out to `curl --connect-to` against the local port | status line, time |
| `hold SECONDS` | Stays connected, prints a status line every 10 s | for soak tests |

Notes:
- `tcp-echo` and `tcp-get` are written in Phase 0 but only compile once `establish_tcp` exists. Guard them with `#ifdef LOKINET_HAVE_TCP` (defined in `lokinet.hpp` by Phase 3) so the tool builds now.
- Install a `SIGPIPE` ignore at start.
- Exit codes: 0 success, 1 failure, 2 timeout, 64 usage.

Android: `tools/CMakeLists.txt` also builds the probe as a plain executable for each ABI when `ANDROID` is set (`add_executable`, linked statically against `liblokinet`). Phase 4 pushes it with `adb push` to `/data/local/tmp`.

## Task 0.5: `tools/tunnel-loopback-test`

Purpose: test `TCPHandle` / `TCPConnection` without Lokinet sessions or a network, so Phase 3's splice rewrite can be developed with a fast loop.

Design:
- One `oxen::quic::Loop`.
- Two plain libquic endpoints on `127.0.0.1` (no manual routing), one connects to the other with throwaway Ed25519 credentials (`quic::GNUTLSCreds::make_from_ed_keys`, as `TCPTunnel` does at `session.cpp:47`).
- Side A: `TCPHandle::make_server` whose connection hook opens a stream on the A→B connection and writes the two-byte port, exactly like `map_tcp_remote_port`.
- Side B: a stream-open callback that reads the port and calls `TCPHandle::connect`, exactly like the receiving handler.
- A plain TCP echo server and TCP client implemented in the test with blocking sockets on helper threads.

To make this possible the splice logic must be callable without a `Session`. Phase 3 task 3.4 moves it into free functions in `llarp/ev/tcp.{hpp,cpp}`; in Phase 0 the test is written against the *current* interfaces and is expected to fail (it records the baseline).

Cases (each prints PASS/FAIL, process exit code is the number of failures):
1. `small`: 1 KiB each way.
2. `large`: 100 MiB each way, content verified by hash.
3. `slow-reader`: sender writes 50 MiB as fast as it can, receiver reads 64 KiB per 10 ms; assert process RSS stays under a limit (for example 64 MiB above baseline).
4. `half-close`: client sends 1 MiB, calls `shutdown(SHUT_WR)`, then reads the full echo.
5. `many`: 200 sequential connections, then assert open file descriptor count returned to baseline.
6. `parallel`: 32 concurrent connections of 4 MiB.
7. `refused`: destination port with no listener; client sees a prompt close, not a hang.
8. `not-allowed`: destination port outside the allow-list (Phase 3).
9. `tunnel-reset`: close the QUIC connection mid-transfer; assert both TCP sockets close within 2 s and a new connection through the same listener port works.
10. `lan-reachability`: assert the listener's bound address is `127.0.0.1`.

Expected in Phase 0: cases 1–9 fail (finding A2 breaks every connect), case 10 fails (A3). Record the output in the Log.

## Task 0.6: `tools/echo-server.py`

A small Python 3 script with no dependencies: `echo-server.py --udp PORT --tcp PORT [--bind ADDR]`. Echoes UDP datagrams and TCP bytes. Used on the server host behind the daemon in the testnet check and in Phase 6.

## Task 0.7: Testnet check (the gate)

Steps:
1. Direct reachability of the bootstrap relay: decode `contrib/bootstrap/testnet.signed` (a bt-encoded list of RelayContacts) to get address and port; the known address is `23.88.6.250`. Check with `nc -u -v -w3 <ip> <port>` and a packet capture that something answers a QUIC initial.
2. `build-host/release/tools/lokinet-probe connect --network testnet --log-level debug --timeout 180`.
3. Record: time to connected, number of RCs learned (`NodeDB` logs `num_rcs`), number of relay connections, whether outbound paths build.
4. If connected: run `hold 600` and note disconnects.
5. Write `docs/plan/testnet-status.md` with date, results, and the relevant log excerpt.

Outcomes:
| Result | Meaning | Next |
|--------|---------|------|
| Connected, paths build, 3 or more relays known | Usable | Continue |
| Connected to the bootstrap relay but fewer than the minimum relays for a path (`MIN_ACTIVE_RCS` in `nodedb.hpp`, default hop count in `[paths] client-hops`) | Network too small | Try `client-hops=1`/`2` in config; if still no paths, stop and decide |
| No answer from the bootstrap relay | Testnet down or moved | Stop. Look for a current bootstrap file in upstream `dev` head (it may have been re-signed), then decide (see README, decision points) |
| RC parse or signature error | The RC expired or the format changed | Compare with upstream head; stop and decide |

## Verification checklist
- [ ] `lokinet-upstream` exists at `50054886`; `diff -rq` shows no differing files in `llarp/` and `include/` beyond the known removed ones.
- [ ] `contrib/make-patches.sh` reports no differences.
- [ ] `contrib/host.sh release`, `debug` and `asan` all build.
- [ ] `lokinet-probe --help` runs on host; the Android executable builds for all three ABIs.
- [ ] `tunnel-loopback-test` runs and its (failing) baseline output is recorded.
- [ ] `docs/plan/testnet-status.md` written, and the gate outcome is "Usable", or a decision has been made.
- [ ] `./contrib/android.sh` still builds all three ABIs.

## Exit criteria
All boxes ticked. If the gate fails, this phase ends with a decision, not with a workaround.

## Risks and fallbacks
- Host static build fails in a dependency: apply the same kind of fix used for Android and record it; if it costs more than a day, build the host variant against system packages instead (`BUILD_STATIC_DEPS=OFF`, needs `libngtcp2-dev`, `libgnutls28-dev`, `libevent-dev`, `libsodium-dev`, `libzstd-dev`, `liboxenc-dev` or submodule) and note the version differences.
- The testnet is down: see the table in 0.7.

## Log
(dated notes go here)
