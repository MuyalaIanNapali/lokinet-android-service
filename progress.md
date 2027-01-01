# Progress

Running log of the implementation of [docs/plan/](docs/plan/README.md). Dates are local (UTC+3).

## Status at a glance

| Phase | Status |
|-------|--------|
| 0: Baseline, re-strip from 0.9.16, host build, probe, gate | **Done** (gate passed; baseline: G1, G3 reproduced; new G9–G12) |
| 1: Build system | **Done** (NDK r30, 3 ABIs, offline cache, deps updated; libuv kept at 1.44.2) |
| 2: Compiler clean-up | **Done**: 0 warnings with -Werror (host + 3 ABIs), ASan/UBSan clean, TSan 0 reports (G31 races fixed), hardening confirmed |
| 3: Stream tunnel | **Done in practice**: G1, G2, G11, G13, G15, G17 fixed; tunnel reconnect on the same port done with G29 |
| 4: Android runtime | **Mostly done**: data dir, hops, network_changed, status API; device network-switch test pending |
| 5: Helper executable (was JNI) and packaging | **Done**: HELPER_CONTRACT v1 helper, 3 ABIs, licences; runs on a Galaxy A35 |
| 6: Server and end-to-end | **In progress**: patched daemon + Docker SNApp; e2e 7/7, outage recovery, phone 7/7; G23–G29 fixed. checks 4/5/6/11/12 pass, hop matrix done, `e2e-results.md` started. Open: 2 h soak, device on mobile data, repeat measurements, go/no-go |
| 7: Final clean-up | Not started |

## Plan change: 2026-11-20

The first plan (Lokinet 0.10, now in `docs/plan-0.10-abandoned/`) failed its Phase 0 gate: the only 0.10 testnet relay (`23.88.6.250:10720`) does not answer, and no newer 0.10 bootstrap exists upstream (`docs/plan-0.10-abandoned/testnet-status.md`).

What was done under the old plan before it stopped:
- `lokinet-upstream` clone at `50054886`.
- `make-patches.sh`, `host.sh`, the probe and the loopback test.
- A 0/10 baseline of the 0.10 tunnel.
- New finding A19: a use-after-free in the disabled 0.10 handler.

**The owner chose to switch to the maintained 0.9 line on mainnet.** Plan v2 was written after the new gate passed.

## Phase 0: Baseline (plan v2)

### 2026-11-20
- **0.1 Reference checkout:** upstream has no `v0.9.16` tag. Release 0.9.16 is `origin/stable` at `72902c93a` (2026-10-09), the source of the Debian/Ubuntu 0.9.16 packages. It is checked out with submodules as a worktree at `~/AndroidStudioProjects/lokinet-upstream-0.9.16`.
- **0.7 Gate: PASS** (`docs/plan/gate.md`). Host static build of 0.9.16 (daemon + `liblokinet.so`) after three host-environment workarounds (H1 zlib URL 404, H2 autotools regeneration, H3 non-PIC libcrypt).
  - Embedded instances become ready on mainnet in 63–100 s cold.
  - Two instances, one serving `127.0.0.1:18080` and one connecting: an HTTP request reached the backend in about 4 s and `HTTP/1.0 200 OK` came back.
  - Defects found: G1 (EOF not delivered; the read waited 30 s), G3 (second stream after close fails), G4 (no on-disk state, so every start is cold), G5–G8.
- **Plan v2 written:** `docs/plan/README.md`, `00-findings.md`, phase files 01–08, `gate.md`.
- **0.2 Re-strip (in progress):**
  - The 0.10 code is archived in `docs/plan-0.10-abandoned/code/`. The tree contents were replaced by the 0.9.16 reference (5,403 files, 75 MB, no `.git*`). `docs/`, `progress.md`, `contrib/make-patches.sh` and `tools/echo-server.py` were kept.
  - First Android build attempt with **NDK r30** failed: libc++ 19+ removed the generic `std::char_traits`, so `std::basic_string_view<unsigned char>` / `<std::byte>` (llarp `ustring_view`, `bstring_view`; about 4 headers) don't compile. That fix is Phase 1 task 1.1. The strip uses NDK **r26.3**, since the file set doesn't depend on the NDK.
- **0.3 `make-patches.sh`:** now compares against the 0.9.16 reference (`llarp/`, `include/`, `crypto/`, `external/{oxen-mq,oxen-encoding,uvw,ngtcp2}`) and skips CMake files. Reports "no differences".
- **0.4 `contrib/host.sh`:** rewritten for 0.9.16. The host workarounds moved into `contrib/host-shims/` (no-op autotools/yacc shims, plus a `pkg-config` wrapper that hides libcrypt).
- **0.5 `tools/lokinet-probe.c`:** written (C API). Subcommands: `connect`, `serve`, `get` (reports first-byte and EOF times separately, to expose G1), `echo` (with `--half-close`), `udp-serve`, `udp-echo`. Added `tools/CMakeLists.txt` and `option(LOKINET_BUILD_TOOLS)`.
  - With r26.3 a second problem appeared: unbound's `configure` actually *runs* `flex`, and the no-op `flex`/`lex` shims fail that check. Removed those shims; only `yacc`, `aclocal-1.16` and `automake-1.16` no-ops remain. Then `liblokinet.so` built for arm64-v8a (145 MB unstripped).
  - **Used-file collection.** Compiler dependency files of the Android build (737 files), plus inputs CMake reads through variables: `configure_file` templates, `contrib/bootstrap/*.signed`, `contrib/patches/*`, `apply-patches.sh`, `version.cpp.in`. Then merged in the dependency files of the earlier host build of the reference (Linux platform files, daemon excluded). `crypto/` is kept whole (its AVX variants may be used by x86_64). Also kept: the licence files of each kept component and the project files.
  - **Deleted 4,561 files.** The tree went from 5,403 files / 75 MB to **850 files / 8.5 MB**. `daemon/`, `gui/`, `pybind/`, `test/` and `win32-setup/` are gone entirely. Most of `external/` went (nlohmann tests/docs, oxen-mq tests, sqlite_orm, pybind11, cpr, ghc-filesystem…).
  - Clean rebuild (Android arm64 + host release with tools) running to verify.
- **0.6 `tools/pair-test.sh`:** written. It runs two serving instances (TCP 18080/18081, UDP 18082) and six parallel clients over mainnet: `get` with tunnel reuse, `get` with close+reopen, a 1 MiB download, 1 MiB echo, 1 MiB echo with half-close, and UDP echo. It prints a PASS/FAIL table.
- **Plan change (Phase 5), 2026-11-20.** The app's session (`route-app-traffic-lokinet`) asked, with owner approval for GPL licence separation, that Phase 5 build a standalone GPLv3 helper executable `liblokinet_helper.so` (JSON-lines stdin/stdout, loopback TCP/UDP tunnels) instead of a JNI library.
  - The contract is `the app's `HELPER_CONTRACT.md``.
  - `docs/plan/06-phase5-jni-and-packaging.md` was rewritten for it.
  - 4 feasibility notes against the 0.9.16 API were appended as §7 of the contract: `tcp` reply timing, `tunnel_closed` source, UDP exposed ports, 1200-byte payloads unmeasured.
  - The app accepted all four notes. Note 1: reply when the listener is bound, no self-probe; contract §3 updated. Note 2: the app re-requests once on a connect failure.
- **0.2 Re-strip, verification:** the first clean rebuild failed, as the plan expected. Restored from the reference:
  - **CMake files that are only read, never executed**, which the trace doesn't record: ngtcp2's `CMakeLists.txt` (read by `file(STRINGS)`) and nlohmann's `cmake/*.in`. Also the host-only `cmake/TargetArch.cmake` and the build-time script `cmake/GenVersion.cmake`. Rule adopted: keep every `CMakeLists.txt`, `*.cmake` and `*.in` of kept components (107 files).
  - **fmt's `include/`, `src/` and top-level files.** Its `CMakeLists.txt` lists all headers, and even `README.md`, as target sources.
  - **Removed `jni/`** (the old VPN JNI wrapper, configured on every Android build), and replaced `add_subdirectory(jni)` with a comment.
  - **Result:** clean builds of Android arm64 (`liblokinet.so` 146 MB unstripped, `lokinet-probe`) and host release (`liblokinet.so` 18 MB, `lokinet-probe`) both **pass**. No `.git*` files remain. `make-patches.sh` reports no differences.
- **0.6 `pair-test.sh` baseline (2026-11-20 21:36):** host release probe, mainnet. The run hit the 15-minute timeout.
  - Servers ready after 97 s (TCP) and 4.5 s (UDP).
  - `get-reopen`: GET 0 got `HTTP/1.0 200 OK` (206 bytes, first byte at 9.2 s), but **EOF never arrived** (read timeout; **G1 reproduced**). GET 1 after `close_stream` + reopen got **nothing** (**G3 reproduced**).
  - `echo-1m` and `echo-half`: **0 of 1 MiB** came back; "Stream connection closed with error 1" (new finding **G11**).
  - `get-reuse` and `get-1m` **never became ready**; `udp-echo` became ready at 180 s, then hit the timeout (new finding **G12**: bootstrap is highly variable).
  - Also new: **G9**, library logs go to stdout despite `lokinet_set_logger` (must fix before the Phase 5 helper, which uses stdout for JSON). **G10**, the embedded context uses the cwd as its data path.
  - `make-patches.sh` still reports no differences.

### Phase 0 checklist
- [x] Reference checkout at `72902c93a` with submodules
- [x] Tree re-stripped; Android arm64 builds `liblokinet.so` from clean
- [x] No `.git*` files
- [x] `make-patches.sh` reports no differences
- [x] `host.sh release` builds (debug variant: built in Phase 2 with the sanitizer variants)
- [x] `lokinet-probe` builds for host and Android
- [x] `pair-test.sh` runs; baseline recorded (G1 and G3 fail as expected; G11 and G12 are new)
- [x] `gate.md` written

**Phase 0 done.** The tree is 850+107 files / ~9 MB of 0.9.16. Next is Phase 1: the NDK r30 `char_traits` fix, host workarounds made permanent, the 3-ABI build, and dependency updates.

## Phase 1: Build system

### 2026-11-20
- **1.1 NDK r30.**
  - Added `cmake/compat/char_traits_compat.hpp`. It supplies `std::char_traits<unsigned char|signed char|std::byte>`, which libc++ 19+ removed, and is force-included into every Android C++ compile from the top-level `CMakeLists.txt`.
  - No `llarp/` file changed, so the server patch stays empty; the daemon on GCC/libstdc++ doesn't need it.
  - Trade-off recorded in the header: specialising `char_traits` for built-in types is formally disallowed. The proper fix (moving to `std::span`) is deferred because it touches protocol code.
  - First r30 test: no `char_traits` errors remain.
  - Separate pitfall: OpenSSL needs `-DANDROID_API` (`StaticBuild.cmake:255` passes `-D__ANDROID_API__=${ANDROID_API}`), otherwise every bionic header fails.
  - `contrib/ndk-version` pins `30.0.15729638`.
- **1.1 `contrib/android-configure.sh` rewritten for 0.9.16.**
  - Settings: pinned NDK; API 29 (`ANDROID_PLATFORM` + `ANDROID_API`); `BUILD_LIBLOKINET=ON`, `BUILD_DAEMON=OFF`, `WITH_BOOTSTRAP/PEERSTATS/PACKAGE=OFF`.
  - Linking: `-Wl,-z,max-page-size=16384`.
  - Targets: `lokinet-shared` (and `lokinet-probe` when `TOOLS=1`).
  - Output: `out/<abi>/liblokinet.so` (stripped) plus `.debug`, the probe, and `out/include/`.
  - Each `.so` is checked by the new **`contrib/check-elf.sh`**: 16 KiB LOAD alignment, NEEDED limited to `libc|libm|libdl|liblog`, required exported symbols.
  - The checker found the r26 output was only 4 KiB aligned; the explicit max-page-size fixes that.
  - Fixed a `pipefail` false negative in the checker itself.
- Three-ABI r30 build running.
- **1.1 continued: first r30 three-ABI build.** Every dependency up to unbound built for arm64, then unbound 1.17 `rrset.c` failed: `pthread_spin_lock` undeclared. The cause:
  - `cmake/StaticBuild.cmake` hard-coded the dependency compilers as `<triple>23-clang` under `prebuilt/linux-x86_64`, so dependencies were compiled for **API 23**.
  - bionic declares `pthread_spin_*` only for API 24+ (`__INTRODUCED_IN(24)`), and r30's clang makes implicit declarations an error.
  - **Fix:** compilers now come from `${ANDROID_TOOLCHAIN_ROOT}/bin/<triple>${ANDROID_PLATFORM_LEVEL}-clang`, with no hard-coded host tag.
  - Autotools is given `AR/RANLIB/NM/STRIP` = NDK llvm tools (the 0.10 lesson: otherwise host binutils produce broken archives).
  - The OpenSSL `PATH` uses the same bin directory.
- **1.2 H2:** `build_external` now passes `DOWNLOAD_EXTRACT_TIMESTAMP ON`, which keeps archive timestamps. (Note: the plan text first said OFF, which is backwards; corrected in `02-phase1-build-system.md`.)
- **1.2 H3:** new `option(WITH_LIBCRYPT)` in `llarp/CMakeLists.txt`, default ON so the daemon is unchanged; `host.sh` passes OFF. The `pkg-config-nocrypt` wrapper is deleted.
- **`host.sh`:** `HOST_SHIMS=0` builds without the autotools shims, to prove H2.
- Running: clean three-ABI Android build (r30), then a shim-less host build.
- **1.1 result: NDK r30 builds all three ABIs.** `out/{arm64-v8a,armeabi-v7a,x86_64}/liblokinet.so` are 13 / 12 / 14 MB stripped, and all pass `check-elf.sh` (16 KiB alignment, NEEDED only bionic, C API exported).
- **1.2 result:** the host build passes with **no shims** (`HOST_SHIMS=0`); autotools no longer tries to regenerate files. `contrib/host-shims/` is deleted and its references removed.
- **1.4 trim.**
  - Linked into `liblokinet.so`: OpenSSL (libssl/libcrypto), expat (for unbound), libsodium, unbound, libuv, libzmq, plus in-tree ngtcp2, oxenmq, oxen-logging, fmt, spdlog.
  - Removed from `StaticBuild.cmake`: the bootstrap-only tail (curl), zlib (built but unused), sqlite (peerstats). It went from 485 to about 370 lines. This also resolves H1 (zlib URL), and `-DZLIB_MIRROR` is gone from the scripts.
- **1.5 dependency updates** (latest stable releases on 2026-11-20, from the GitHub releases API):

  | Dependency | Old | New | Hash source |
  |---|---|---|---|
  | OpenSSL | 3.0.7 | 3.5.9 (3.5 LTS; 4.x skipped as a new major) | published `.sha256` ✔ |
  | expat | 2.5.0 | 2.10.0 | HTTPS from the GitHub release |
  | unbound | 1.17.0 | 1.26.2 | published `.sha256` ✔ |
  | libsodium | 1.0.18 | 1.0.22 | HTTPS from download.libsodium.org |
  | libzmq | 4.3.4 | 4.3.5 | HTTPS from the GitHub release |
  | libuv | 1.44.2 | 1.53.0 | HTTPS from dist.libuv.org (no SHASUMS file published there) |

  - OpenSSL's mirror moved to its GitHub release URL.
  - Submodules (oxenmq, oxenc, oxen-logging/fmt/spdlog, uvw, ngtcp2) are **not** updated, per plan: they must match the server, and ngtcp2 is API-locked to the 0.9 QUIC code.
- **1.3 offline cache:** new `contrib/fetch-deps.sh`. It parses the versions, mirrors and hashes from `StaticBuild.cmake`, fills `deps-cache/` and verifies it (6/6 OK). The scripts pass `LOCAL_MIRROR=file://…/deps-cache`.
  - Unprivileged `unshare -n` is not permitted on this host, so offline is proven by building with all proxy variables pointed at a dead port (`127.0.0.1:9`).
  - Running: clean three-ABI Android build plus host build with the new dependencies, through the dead proxy.
- **1.3/1.5 verified.**
  - First attempt: CMake 4.2 rejects a `file://` entry inside a multi-URL list ("At least one entry of URL is a path"; reproduced in isolation). `build_external` now uses the cached tarball alone if present, otherwise only the remote URLs. The hash is still checked.
  - Result: clean builds of all three ABIs (armeabi-v7a 13 MB, x86_64 15 MB, arm64-v8a 14 MB; all pass `check-elf.sh`) and the host release build **pass with the new dependencies, entirely offline** (every proxy variable pointed at `127.0.0.1:9`).
  - No source changes were needed for OpenSSL 3.5, unbound 1.26, libuv 1.53 (uvw unchanged), libsodium 1.0.22, libzmq 4.3.5 or expat 2.10.
  - `make-patches.sh` still reports no differences: all Phase 1 changes are in build files.
- **1.6 (app wrapper script):** deferred to Phase 5. The app's contract changed the deliverable to `liblokinet_helper.so`, so the wrapper changes once, there.
- Running: `pair-test.sh` on the new host build (no-regression check).
- **Phase 1 regression pair-test (new dependencies, 2026-11-20):**
  - **UDP works:** `udp-echo` 100/100, 0 % loss. But RTT min/median/p95/max is 684/694/707/719 ms, far above the 300 ms go criterion (path length/latency is a Phase 6 topic).
  - **All TCP cases failed:** `get-reuse` 0/3 (no bytes at all); `get-reopen` 0/2; `get-1m` only 3,718 of 1,048,576 bytes in 92 s (first byte at 26 s); `echo-1m` 0 bytes (G11); `echo-half` never ready.
  - This is worse than the Phase 0 baseline, where GET 0 got its whole small response. Cause unknown: the new dependencies (libuv 1.53 is the prime suspect) or mainnet variance (G12).
  - **A/B running:** the same probe built against the untouched reference host build (old dependencies), same `pair-test.sh`.
- **Read-only diagnosis for Phase 3:** root causes of **G1/G2** (FIN handling in `llarp/quic/`) and **G11** (the inbound filter returns −1 and `allow_connection` stops at the first handler) are written in `docs/plan/00-findings.md`.
- **A/B result (old dependencies, the reference host build, same probe and test):**
  - `get-1m` received the **whole 1,048,781 bytes** (first byte 4.7 s; only the EOF hung, G1).
  - `get-reuse` GET 0 got its 206 bytes; GET 1/2 got nothing (G3).
  - `echo` 0 bytes (G11); servers ready in 64–105 s.
  - With the new dependencies, `get-1m` got only 3,718 bytes. **A TCP-path regression from the dependency update is likely.** libuv (the tunnel's TCP side, via uvw) is the prime suspect.
- **Bisect step 1:** libuv reverted to **1.44.2** (the reference's SHA-512, verified; tarball in `deps-cache/`), all other updates kept. Host rebuild and pair-test running.

### 2026-11-21
- **Bisect step 1 result (libuv 1.44.2, other dependencies new):**
  - `get-reuse` GET 0 and **GET 1** both got their 206 bytes (GET 2 nothing), so G3 is not deterministic.
  - `get-reopen` GET 0 ok, GET 1 nothing.
  - `get-1m`: 245,707 of 1,048,781 bytes in 181 s.
  - Some clients ready in **3.5 s** and **9.5 s**, others in about 64 s.
- **Conclusion:** mainnet variance dominates. Single runs can't attribute a regression (1 MiB fully / 3.7 KB / 245 KB across the three runs). Decision per the plan rule "if an update breaks or is unclear, keep the old version": **libuv stays at 1.44.2** (the version 0.9.16's uvw targets), documented in `StaticBuild.cmake`. The other five updates are kept. All remaining TCP failures match known defects G1/G3/G11.
- **Final dependency set:** OpenSSL 3.5.9, expat 2.10.0, unbound 1.26.2, libsodium 1.0.22, libzmq 4.3.5, **libuv 1.44.2 (unchanged)**.
- **Lesson for Phases 3–6:** a pass/fail judgement on mainnet needs repeated runs (the plan's "3 of 3"), and ideally both ends on the same host with path variance accepted.
- Running: offline rebuild of the three Android ABIs with libuv 1.44.2.
- **Final Phase 1 build (offline, libuv 1.44.2):** all three ABIs pass `check-elf.sh` (arm64-v8a 14 MB, armeabi-v7a 13 MB, x86_64 15 MB stripped). `out/<abi>/` holds `liblokinet.so`, `.debug` and `lokinet-probe`, plus `out/include/`.

### Phase 1 checklist
- [x] Clean `./contrib/android.sh` builds all three ABIs (NDK r30)
- [x] `check-elf.sh` passes for each
- [x] Host build passes with no shims and no pkg-config wrapper
- [x] Second clean build passes offline (dead-proxy method; `unshare -n` not permitted)
- [x] `pair-test.sh` shows no regression attributable to the final dependency set (libuv kept at 1.44.2; remaining failures are the known G1/G3/G11)
- [x] `make-patches.sh` output: still empty (all Phase 1 changes are build files)
- [x] Dependency table recorded
- [ ] 1.6 app wrapper: deferred to Phase 5 (the deliverable became `liblokinet_helper.so`)

**Phase 1 done.** Order from here: **Phase 3 next** (the plan allows it before Phase 2, and the app's helper depends on it), then Phase 2.

## Phase 3: Stream tunnel

### 2026-11-21
- **3.2 G1/G2 (half-close) implemented**, as diagnosed in `00-findings.md`:
  - `llarp/quic/stream.hpp`: new `Stream::fin_callback`, called by `Connection::stream_receive` when the peer's FIN arrives.
  - `connection.cpp` `stream_closed`: always invokes `close_callback` on full close, then clears it so it can't run twice. The old `was_closing` check skipped teardown whenever we had sent our FIN first.
  - `stream.cpp` destructor: fallback notification uses the same "callback still set" rule.
  - `tunnel.cpp` `install_stream_forwarding`:
    - TCP EOF now stops reading and sends FIN (graceful `close()`) instead of closing the socket.
    - Peer FIN calls `shutdown_tcp_write()`: libuv shutdown after queued writes.
    - Full close: `close_tcp_pair` never drops queued data. It shuts down first if needed and closes in the `ShutdownEvent` handler; uvw `empty<ShutdownEvent>()` and `writable()` distinguish "shutdown done" from "pending".
    - Errors now also close the socket (it used to leak).
    - **`TCP_NODELAY`** on every tunnelled socket (helper contract §4).
- **G11 fixed:** `accept_port` (`lokinet_shared.cpp`) returns −2 ("not mine") instead of −1, so every `lokinet_inbound_stream` port is reachable. The port is now stored as `uint16_t`, which was a little-endian-only read before.
- **G13 found and fixed:** connection-level flow-control credit was lost for every stream's final chunk.
- Host build OK. `make-patches.sh` now emits a 5-file patch (`connection.cpp`, `stream.cpp`, `stream.hpp`, `tunnel.cpp`, `lokinet_shared.cpp`).
- Running: pair-test with these fixes.
- **3.1 loopback-only:** `lokinet_outbound_stream` now refuses (`EINVAL`) an explicit local bind address outside 127.0.0.0/8 or `::1`. The default `NULL` is `127.0.0.1:0` as before. UDP needs no change: the 0.9 embedded UDP API is callback-based and opens no local sockets (the helper's own sockets will bind `127.0.0.1`).
- **3.4 `[network] quic-listen`** (daemon side, replaces the in-memory `quic_listener` RPC):
  - Value is `PORT` (connects to `127.0.0.1:PORT`) or `PORT=HOST:PORT`; multi-value; default empty = refuse.
  - Parsed into `NetworkConfig::m_quicListen` and registered in `service::Endpoint::Configure` as `TunnelManager::listen` handlers that return `nullopt` for other ports. They are registered before the first introset, so QUIC support is advertised.
  - Compiles; verification on the real daemon is Phase 6.
- First pair-test with the fixes: the TCP server instance **never became ready in 300 s** (couldn't publish its introset: G12). `pair-test.sh` timeouts were raised (servers 600 s, clients 480 s) and it was rerun.
- New cosmetic finding **G14**: the version string is `lokinet-0.9.16-fatal: not a git repository…` because `GenVersion` asks git and the tree has none. Fix in Phase 2.
- **Pair-test with the Phase 3 fixes (2026-11-21 00:20, mainnet):**

  | Case | Result |
  |------|--------|
  | `get-reuse` | **PASS 3/3**: EOF arrives 3–26 ms after the response. **G1 fixed on mainnet.** |
  | `get-1m` | **PASS**: the full 1,048,781 bytes **with** EOF; first byte 10 s, done at 55 s (about 23 KB/s, slow) |
  | `get-reopen` | GET 0 OK, **GET 1 FAIL**: the second tunnel's QUIC handshake times out (`ERR_HANDSHAKE_TIMEOUT`). **G3 remains.** |
  | `echo-1m` | 350,855 of 1,048,576 bytes echoed, then a stall. **G11 fixed** (the port is now reached), but the upload direction stalls; the server logs bursts of `ERR_PROTO` at those times (new finding G15) |
  | `echo-half` | 0 bytes, ended at 25 s |
  | `udp-echo` | 99/100, median RTT 1,048 ms (p95 1,231) |
- **G3 analysis so far:**
  - The client's "packet to invalid/closed client" warnings are the old server connection still sending after the first tunnel was erased, which is harmless.
  - The failure is the second tunnel's handshake. Connection IDs are random and routing is by destination ID, so it is not a CID clash.
  - Info-level logs don't show the cause; a debug-level two-instance run is in progress.
- **G3 investigation (debug runs, 2026-11-21).** Reproduced reliably: after `lokinet_close_stream`, every new tunnel to the same remote fails its QUIC handshake. Facts so far:
  - The server **does** receive the new Initial (path port `:1`) and answers.
  - The client drops every answer as "packet to invalid/closed client", and tunnel 1 times out.
  - Suspect: something differs between the pseudo-port the server stamps and the client's tunnel map. Port 0, the first tunnel, is immune to byte-order mistakes.
  - Also found (**G16**): the server creates a **new duplicate connection for every retransmitted Initial**. It doesn't recognise the client's original DCID, so each retransmit gets `Accepting new connection` with the same `original_dcid`.
  - Also found (**G17**): the client **segfaulted at exit** (`lokinet_context_free` after three tunnels). Not yet traced; may relate to the Phase 3 close-callback changes.
  - Added a diagnostic: the drop message now logs the received pseudo-port and the open client tunnel ports. A rerun with that diagnostic was started (`scratchpad/g3.txt`); its result is not yet read.

## STOPPED HERE (usage limit, 2026-11-21)
**Next steps, in order:**
1. Read the `g3.txt` rerun and `scratchpad/g3/cli.out` (grep "invalid/closed client pport") to pin G3. Then fix G3, G16 (map the original DCID to the accepted connection) and G17 (gdb the core dump).
2. Investigate the echo upload stall (G15: `ERR_PROTO` bursts on the server during uploads) and `echo-half`.
3. Rerun `tools/pair-test.sh` 3 times; then do task 3.5 (load tests) and 3.6 (patch dry-run against the reference).
4. Phase 2 (compiler clean-up, including G14 version string), then Phases 4–7.

The current patch set has 8 modified files (`make-patches.sh`): `lokinet_shared.cpp`, `quic/{connection.cpp,stream.cpp,stream.hpp,tunnel.cpp}`, `config/config.{hpp,cpp}`, `service/endpoint.cpp`.
- **G3 diagnostic rerun (2026-11-21):** the serving instance became ready, but the client did not finish within the 1500 s timeout (EXIT=124); no drop lines were logged. The run needs repeating (`scratchpad/g3.sh`).

### 2026-11-21 (continued)
- **G3 root cause found and fixed.** The diagnostic showed every dropped reply was for the *old* pseudo-port 0, so replies for the new tunnel were reaching it and being discarded silently.
  - **Cause:** `Endpoint::receive_packet` gave every incoming packet the local path `[::]:0`, but a tunnel client's connection path is `[::]:<pseudo-port>`. ngtcp2 drops packets whose path doesn't match, so only the tunnel with pseudo-port 0 could ever work.
  - **Fix:** use the endpoint's own `local_addr`. The server is unchanged (`[::]:0`).
- **G16 fixed:** the server registers the client's original DCID as a weak alias of the accepted connection, so retransmitted Initials no longer create duplicate connections.
- **G17 traced (gdb) and fixed:** a use-after-free of `Connection` from a TCP `CloseEvent` during shutdown.
  - `Stream` now keeps a `weak_ptr` to its connection, and all 5 `io_ready()` calls plus the shutdown call are guarded.
  - `ClientTunnel`'s destructor unlinks each socket from its stream before closing it.
- Running: the targeted reopen test with these fixes.
- **Targeted reopen test with the G3/G16/G17 fixes: PASS.**
  - `get --count 3` with close and reopen of the tunnel each time: **3/3 OK**, EOF 1–74 ms after the response.
  - The server accepted exactly 3 connections, one per tunnel, so there are no duplicates (G16).
  - The client exited without a crash (G17).
- Running: full pair-test with all fixes (checking G15 upload stall and `echo-half`).
- **3.6 patch set:** 10 files (`config/config.{cpp,hpp}`, `lokinet_shared.cpp`, `quic/{connection.cpp,endpoint.cpp,server.cpp,stream.cpp,stream.hpp,tunnel.cpp}`, `service/endpoint.cpp`). A `patch --dry-run` against a fresh copy of the 0.9.16 reference applies cleanly. The daemon build with the patch is Phase 6.1.
- **Android:** the incremental build with all Phase 3 changes passes for all three ABIs (NDK r30), and `check-elf.sh` is OK.
- **Full pair-test with all fixes (stopped after 30 min):**
  - **`get-reopen` 2/2 PASS** (G3 confirmed in the full test).
  - `get-1m` got `404`, because a **stray `http.server` from an earlier targeted run** was holding port 18080 (test-harness issue; `pair-test.sh` now refuses to start when a test port is taken).
  - `echo-1m` 0 bytes and `echo-half` 215 KB then stall: **G15 remains**, with `ERR_PROTO` on both sides.
  - `get-reuse` never became ready: still building paths after 30 min ("no first hop candidate", G5/G12) and never timing out, because of new finding **G18**.
  - `udp-echo` 98/100, median 889 ms.
- **G18 fixed (with G7):** `lokinet_wait_for_ready` now has a real deadline and releases the context lock while it waits.
- **G15:** building the host **debug** variant (ngtcp2 tracing is only compiled in without `NDEBUG`) for a trace-level echo run.
- **G14 fixed (Phase 2 item, done early):** the version comes from `LOKINET_VERSION_TAG` (default `android.1`, so `lokinet-0.9.16-android.1`) instead of git's error text; git is consulted only if a `.git` directory exists. This also replaces the deprecated `exec_program`.
- **G15 investigation, part 1.** A debug build is needed for ngtcp2 tracing.
  - First trace run: the debug *server* never became ready in 600 s (G12). It was rerun with a release server and a debug client.
  - Second run: the debug client **aborted** on its first tunnel with `ngtcp2_conn.c:970: conn_new: Assertion callbacks->delete_crypto_aead_ctx failed`. That is new finding **G19**: three required ngtcp2 callbacks were never set.
  - G19 fixed. Debug and release are rebuilding (the release also gets the G14 version tag), and the echo trace is rerunning.
- **Echo trace rerun after G19:** `echo` of 256 KiB through the tunnel: **OK, all bytes**, and **0 `ERR_PROTO`** on both sides (debug client, release server). The version string is now `lokinet-0.9.16-android.1`. Which change ended the `ERR_PROTO` errors is not yet proven; the 1 MiB / half-close pair-test is running.
- **G9 fixed (Phase 4.1 item, done early because the helper needs it):** the router's logging setup no longer replaces a sink installed by `lokinet_set_logger` (new `LoggingConfig::m_keepSinks`, set by `lokinet_context_start`). Verified: with the probe's stderr callback, stdout carries **only** the probe's result line, and all 158 log lines go to stderr.
- **G6 fixed:** the two direct `std::cout`/`std::cerr` writes in `lokinet_shared.cpp` now go through the logger.
- **G18 confirmed:** `--ready-timeout 10` ends after 10 s.

## Phase 4: Android runtime (started early: the helper needs these)

### 2026-11-21
- **4.2 `lokinet_set_data_dir(path, ctx)`** (new C API, declared in `include/lokinet/lokinet_context.h`):
  - Creates and checks the directory (write test). Sets the router data directory, which also stops the working-directory use (**G10**).
  - Switches the embedded context from its hard-wired in-memory `NodeDB()` to the normal disk-backed node database in `<dir>/nodedb` (**G4**).
  - Profiles stay off and no key is written. Without the call, behaviour is unchanged (nothing on disk).
- **4.3 `lokinet_set_keyfile(path, ctx)`:** persistent identity, for test servers only; the helper must never call it (contract: the client address is ephemeral).
- Probe: new `--data-dir` and `--keyfile` options.
- Running: cold vs warm start measurement (one cold, two warm, same data directory).
- **Warm start measured (host, mainnet, 2026-11-21):**
  - Cold: **98.6 s**. Warm: **2.3 s** and **2.0 s**, roughly 45 times faster; target was < 20 s, so **G4 fixed**.
  - Every start still gets a **new `.loki` address** (ephemeral, as the contract requires).
  - The data directory holds only `nodedb/` (21 RCs loaded on warm start, 1 invalid RC removed), with **no key file**.
- **4.5 `lokinet_network_changed(ctx)`** (new C API): debounced at 2 s. It runs upstream's own network-change routine `Router::Thaw()` on the loop, which closes every outbound link session and thaws the endpoints so paths are rebuilt. Device verification is pending.
- **Full pair-test with all fixes (2026-11-21 02:30):**
  - **`get-reuse` PASS 3/3, `get-reopen` PASS 2/2, `udp-echo` PASS** (100/100, 0 % loss, median 789 ms).
  - `echo-half`: 924 KB of 1 MiB (up from 215 KB), then a stall; the client logged 60 `ERR_PROTO`, the server 0. **G15 persists.** A trace run with a 1 MiB half-close echo is in progress.
  - `get-1m`: "QUIC tunnel … failed during path build; aborting tunnel", a network failure. It exposed **G20**: an aborted tunnel's local port is dead for good.
  - `echo-1m`: never became ready (G12).

## Phase 5: Helper executable

### 2026-11-21
- **`helper/lokinet_helper.cpp` + `helper/CMakeLists.txt` written** to HELPER_CONTRACT v1:
  - **Build:** compiles `lokinet_shared.cpp` in and links `lokinet-amalgum` statically. It is a PIE named `liblokinet_helper.so` (18.5 MB on host). New `LOKINET_BUILD_HELPER` option, on by default.
  - **Pipe:** JSON-lines control on stdin/stdout via the in-tree nlohmann; logs to stderr only; level capped at debug (no trace).
  - **Events:** `hello` (protocol 1, version from `LOKINET_VERSION_TAG`); `state` events from a 500 ms status poller (`failed` after 300 s, but it keeps trying).
  - **`tcp`:** `lokinet_outbound_stream` bound to 127.0.0.1, idempotent per `(host,port)`. **G20 mitigation:** before handing back a cached tunnel, check its listener; if it's dead, reopen it and emit `tunnel_closed`.
  - **`udp`:** loopback socket. Each new source port gets its own `lokinet_udp_bind` (distinct exposed port from 10000) plus a background `lokinet_udp_establish` (up to 30 s). Replies go to the originating source port; flows expire after 60 s idle; non-loopback senders are ignored.
  - **`status`, `network_changed`, `close`**, and the contract's error codes.
  - **Exit:** on stdin EOF or SIGTERM, with a 5 s watchdog. `lokinet_set_data_dir` is used (warm start); **`lokinet_set_keyfile` is never called** (ephemeral identity).
- **`tools/helper-test.py`:** contract test over mainnet. It covers hello, `not_ready`, `state:ready`, status, `bad_host`/`bad_request`, the tcp tunnel plus idempotency plus 5 GETs, udp from 3 source ports with 1200-byte payloads, distinct remote flows, `network_changed`, close, "only JSON on stdout", "no key file", and exit within 5 s on stdin EOF. Running.
- **1 MiB half-close echo trace:** **all 1,048,576 bytes echoed, 0 `ERR_PROTO`**, but no final EOF. The trace shows the client's FIN went out (02:29:05) and the server's FIN never arrived. Root cause, **G21**: `sent_fin` was set *before* `add_stream_data`; if that write produced nothing (congestion window full right after bulk data), the FIN was never sent nor retried. **Fixed:** FIN is marked sent only after ngtcp2 took all remaining data. Verification run in progress.
- **`ERR_PROTO` (G15):** gone in the last two trace runs (256 KiB and 1 MiB). The client still logged 60 in the pair-test just before; it needs another full pair-test to settle.
- **helper-test.py first run: 17/19 PASS:**
  - hello `0.9.16-android.1`; `not_ready` before ready; ready after 122 s (cold).
  - status, bad_host, bad_request, tcp tunnel, idempotent, **5/5 HTTP GETs with EOF through one port**.
  - network_changed, close, close-unknown → bad_request.
  - **stdout carries only JSON (0 stray lines)**; data dir holds only `nodedb` (no key); **stdin EOF → exit 0 in 1.4 s**.
  - The 2 UDP failures come from the test's *server* side: the embedded UDP server keys flows by remote address only (**G22**), so 3 client source ports collapse into 1 flow. The real server (TUN daemon) keeps source ports; distinct 5-tuples are a Phase 6 check.
- Running: the Android build of the helper for all three ABIs.
- **Android helper build: all three ABIs OK.** `out/<abi>/liblokinet_helper.so` is 11 MB (arm64-v8a), 9.7 MB (armeabi-v7a), 12 MB (x86_64) stripped. Each is a PIE (DYN) with interpreter `/system/bin/linker64` (`linker` on armv7), NEEDED only `libc libm libdl liblog`, 16 KiB aligned (`check-elf.sh` OK). This build predates the G21 fix, so a rebuild is due.
- **Licence bundle:** new `contrib/collect-licenses.sh`, wired into the generated Makefile as `out/licenses/`. It collects GPLv3 (`COPYING`), 16 component licences, `README.md` (index) and `SOURCE.md` (base commit, patch set, build scripts, NDK version, source offer). Tested: 19 files.
- **G20 root cause found and fixed in liblokinet:** a new tunnel gets **one** path-build attempt of `open_timeout = 4s` (`tunnel.hpp:50`) and is aborted if that fails, which happens often on mainnet (2 of the last 5 runs). `TunnelManager::open` now retries `EnsurePathTo` up to `open_attempts = 8` times (about 32 s) before aborting. The retry chain is held by the pending hooks, so there is no leak or cycle. The helper keeps its cached-port check as a second line of defence.
- Running: full pair-test with all fixes (G1–G3, G11, G13, G16–G21).
- **Android rebuild with the G20/G21 fixes (02:46):** all three ABIs OK. `out/licenses/` now exists (19 files). The app's session was notified to recopy; it has already integrated helper v1. Its opt-in `RealHelperTest` passed against the host helper on mainnet (hello/protocol, READY in about 70 s cold, bad_host, clean stop, no key file). It rewrote its `build-android.sh` to copy `liblokinet_helper.so` and `out/licenses/`.
- **the app:** copied the rebuilt helper (3 ABIs) and all 19 licence files. The debug APK contains `lib/<abi>/liblokinet_helper.so` and `COPYING`. Its `RealHelperTest` passes against the new host build: READY with a warm data dir, about 8.6 s for the whole test.
- **Regression pair-test with all fixes (2026-11-21 03:05): 4/6 PASS, the best so far.**

  | Case | Result |
  |------|--------|
  | `get-reuse` | **PASS** 3/3 |
  | `get-reopen` | **PASS** 2/2 |
  | `get-1m` | **PASS**: the full 1,048,781 bytes **with** EOF, first byte 5.9 s, done at 35 s (about 30 KB/s) |
  | `udp-echo` | **PASS**: 100/100, 0 % loss, median 985 ms |
  | `echo-half` | 676 KB of 1 MiB, then a stall, with **0 `ERR_PROTO`** |
  | `echo-1m` | never became ready (G12) |

  No tunnel aborts and no path retries were needed in this run.
- **G15 status:** the `ERR_PROTO` part is gone in the last three runs (it was most likely a consequence of G16/G19/G21). What remains is that **bidirectional bulk transfers (echo) stall partway with no error**; one-way downloads complete.
  - Checked and ruled out for this sequence: the `is_closing` early return in `Stream::handle_unblocked` (the local EOF can't be read while the TCP read is paused); the ACK → `available_ready` → `handle_unblocked` path is wired.
  - Next steps: a trace of a failing echo (`scratchpad/g15b.sh`), and check whether the send loop reschedules itself after `max_stream_packets = 15` (`connection.cpp`).
  - **Impact on the app:** large uploads (attachments) may stall. Downloads and request/response traffic work.
- **6.1 patched daemon built:** new `contrib/build-daemon.sh` copies the pristine reference, applies the patch set (10 files, clean), uses this tree's `StaticBuild.cmake` (new dependencies, offline cache), and builds `daemon/lokinet`. Result: **`lokinet-0.9.16-android.1`**, 18.8 MB, at `~/AndroidStudioProjects/lokinet-daemon-build/build/daemon/lokinet`.
- **Phase 6 environment:** no sudo, but Docker works (user in group `docker`, server 29.4.2, `/dev/net/tun` present). Plan: run the TUN daemon in an Ubuntu 26.04 container with `--cap-add NET_ADMIN --device /dev/net/tun`.

## Phase 6: Server and end-to-end

### 2026-11-21
- **6.2 `contrib/server/`** (new):
  - `lokinet.ini`: TUN `lokitun0` 10.67.0.1/16, persistent `keyfile`, `hops=${HOPS}`, `quic-listen=18080,18081` (test backends; production would use `quic-listen=443`), api off.
  - `Dockerfile`: Ubuntu 26.04 with python3, matching the daemon's glibc.
  - `start.sh`: test backends (HTTP 18080, TCP echo 18081 on 127.0.0.1; UDP echo 7000 on all addresses, for TUN delivery), then the daemon.
  - `run-test-server.sh [HOPS]`: builds and starts the container with `NET_ADMIN` + `/dev/net/tun` and a named volume so the key, and therefore the address, survive restarts.
- **The daemon runs in the container.**
  - Log: `accepting QUIC stream tunnels to port 18080 -> 127.0.0.1:18080` (and 18081). **The `quic-listen` option works on the real daemon.**
  - TUN `lokitun0` is up as 10.67.0.1. Test SNApp address: `pi5cg419si4f8kgm9jxjdqi7fe849zwuikj6m8fthaagmkbnppoo.loki`.
- **New C API `lokinet_set_path_hops(hops, ctx)`** (`[network] hops`, 1–8, default 4) plus probe `--hops`, so path length can be measured from the client side. With 4 hops on each side a round trip crosses about 16 relay hops, which fits the measured 0.8–1.0 s.
- **`tools/e2e.sh`**: GET reuse ×5, 1 MiB GET, 1 MiB echo, half-close echo, UDP echo at 160 B and 1200 B, and a port outside `quic-listen` that must be refused. First run (client hops 4, server hops 4) in progress.

### 2026-11-22
- **First e2e run failed 0/5 GETs:** in TUN mode the daemon delivers `quic-listen` streams to `<ifaddr>:<port>` (10.67.0.1, `tun.cpp` `listen()`), not 127.0.0.1. Fixed in the test server, not the daemon: the backends in `contrib/server/start.sh` bind 0.0.0.0, and `lokinet.ini` documents the rule for production. `run-test-server.sh` now skips the placeholder `yyyy….loki` address in the log.
- **e2e run 2 (client hops 4, server hops 4): 5/7 PASS.**

  | Case | Result |
  |------|--------|
  | `get-reuse` | **PASS** 5/5 (first byte 6.4 s, then about 1.4 s each) |
  | `get-1m` | FAIL: client NOTREADY after 480 s (G12, client bootstrap, not the server) |
  | `echo-1m` | **PASS** 1 MiB echoed in 48 s (first full 1 MiB echo through the real daemon) |
  | `echo-half` | FAIL: 537 KB of 1 MiB, then a read timeout (**G15** stall persists) |
  | `udp-160` | **PASS** 200/200, 0 % loss, median 861 ms |
  | `udp-1200` | **PASS** 100/100, 0 % loss, median 972 ms |
  | `refused` | **PASS**: port 18099, not in `quic-listen`, gets no response |
- **G15 is not gone:** in that run the *daemon* logged 135 `ERR_PROTO` in bursts during `echo-half` (06:14:20–06:16:16 UTC), while the client logged none. The daemon carries the same QUIC sources as this tree. Candidate ngtcp2 0.1.0 checks: `conn_recv_ack` "ACK of unsent packet" (`ngtcp2_conn.c:5026`) and incorrect reserved bits (`:8419`). The send path was checked and ruled out: `PutBuffer` copies, so there is no send-buffer reuse.
- **New diagnostic `LOKINET_NGTCP2_LOG`** (`llarp/quic/connection.cpp`), working in any build type and off by default:
  - `1`: ngtcp2's frame/packet log to stderr.
  - `ring`: the last 2000 lines kept in memory and dumped to stderr only when `read_pkt` fails (`endpoint.cpp`).
  - `run-test-server.sh` passes it into the container.
- **With the full stderr log, G15 did not reproduce:**
  - 2-client trace: both 1 MiB echoes OK, half-close included.
  - Full e2e: **7/7 PASS** (first full pass: `get-1m` 1,048,781 B in 51 s, `echo-half` 1 MiB with EOF in 50 s, UDP 200/200 and 98/100), 0 `ERR_PROTO`.
  - So the failure looks timing-dependent.
- Running: up to 3 e2e runs in `ring` mode to catch it at normal speed.
- **Ring-mode runs (3):**
  - Run 1: 0/7 (mainnet bootstrap; 6 clients NOTREADY).
  - Run 2: 4/7 with no dumps (see G23).
  - Run 3: 5/7 with **169 ring dumps on the clients** (`echo-1m`, `echo-half`).
- **G15 root cause found.** The first dump shows the client's last sent packet number was 2138, and it received an ACK with `largest_ack=2191`, i.e. ACK of an unsent packet (`ngtcp2_conn.c:5026`, `ERR_PROTO`).
  - 2191 − 256 = 1935, exactly the one packet missing from the ACK ranges (`[2037..1936]`, `[1934..1910]`). The late packet 1935 was sent with a 1-byte truncated packet number and the server reconstructed it as 2191.
  - In standard QUIC such a mis-decoded packet fails AEAD and is dropped. **Lokinet's QUIC uses null packet protection**, so it was accepted, and every later ACK of it is a protocol error. Onion paths reorder by more than 128 packets under bulk load, so this is timing-dependent; the slow stderr log hid it.
  - **Fix:** `pktns_select_pkt_numlen` (`external/ngtcp2/lib/ngtcp2_conn.c`) always returns 4 (window 2^32). The receiver reads the length from the header, so unpatched peers are compatible. It costs at most 3 bytes per packet and is in the patch set, so both helper and daemon get it.
- **New finding G23 (run 2):** clients logged `OBContext:<snapp> no cached key after sending intro, we are in a fugged state` (16–109 times) during heavy mainnet path failure (`no first hop candidate` about 500 times, 7 % build success). Upstream `OutboundContext::Pump` then discards the session. GETs and echoes got 0 bytes until the read timeout. Open; to investigate after G15 is verified.
- Running: 3 e2e runs with the G15 fix (ring mode, to count any remaining `ERR_PROTO`).
- **G15 fix verified, 3 runs:** **0 `ERR_PROTO` in all three** (ring mode on all sides). Run 2: **7/7 PASS** (all bulk transfers complete). Run 1: 0/7, mainnet (no client ready). Run 3: 5/7, stalls from path loss (`no path for intro`), not QUIC. **G15 closed.**
- **The ~63 s cold start is not network variance: new finding G25.** In all 4-connection runs, ready times cluster at 62–66 s. The client timeline:
  - Two bootstrap sessions are established within 1 s, but bootstrap nodes are never first hops (`SelectFirstHop`).
  - The startup explore's DHT sends call `PersistSessionUntil(+1min)` (`dht/context.cpp:484`). `CheckPersistingSessions` keeps all 4 bootstrap sessions for a minute and re-dials the unreachable ones.
  - Established + pending bootstrap sessions fill `min-connections=4` (`Router::Tick` counts pending), so `ConnectToRandomRouters` is never called until the persistence expires at 60 s. The first path is built about 1.3 s later.
  - **Confirmed:** with the new `lokinet_set_router_connections(8, 12)` (probe `--connections`, e2e `CONNECTIONS=`), all 13 clients were ready in **2.5–5.0 s**.
  - **Fix (`router.cpp` Tick):** a client doesn't count bootstrap sessions (established or pending) toward its connection target.
- **New finding G24 (the SNApp died after about 15 min):**
  - After about 15 minutes the daemon was left with zero link sessions and never reconnected: about 19,000 `no first hop candidate`, introset unpublishable, every client got `half open state` and 0 bytes.
  - Cause (upstream `Builder::HandlePathBuildTimeout`): after a path-build timeout it looks up every hop's RC, and on any non-success it **disconnects the router and removes it from the nodedb**. `RouterNotFound` also covers "lookup couldn't be sent / no answer", which is the norm when our own connectivity is poor. So a burst of timeouts deleted the live first hops (6 at once at +15m22s), which caused more timeouts, until the nodedb was drained: a death spiral.
  - **Fix:** remove only on `InvalidRouter` or `BadRC` (positive evidence). On `RouterNotFound`, keep the router; the profiler (`MarkPathTimeout`) already avoids it and stale RCs expire.
- **New C API `lokinet_set_router_connections(min, max, ctx)`.** Also fixed the crossed doc comments for `lokinet_set_path_hops`/`lokinet_set_keyfile` in `lokinet_context.h`.
- Running: 3 e2e runs with the G24 and G25 fixes, at default connections (4/6), on a fresh SNApp.
- **First G24 fix was incomplete:** the SNApp failed to come up in 15 min.
  - Warm start: 4 sessions to non-bootstrap relays at once, then **0 of 1801 path builds succeeded** (all timeouts, each first hop used about 450 times).
  - The profiler correctly rated them bad (`no first hop candidate` 1,978 times), but their sessions still satisfied `min-connections`, so no replacement was dialled. Old upstream only escaped this by deleting relays, which is what caused G24.
  - **Refined fix:** on an inconclusive lookup, keep the relay in the nodedb, and if `IsBadForPath` is now true, close its session (`DeregisterPeer`) so a replacement first hop gets dialled.
- Running: verification again (same SNApp volume, so the same bad warm start is the first test).
- **G24/G25 verification (fresh SNApp, default 4/6 connections):**
  - SNApp up in 3 s (warm).
  - **Clients ready in 3.0–5.3 s (median 3.8–4.0 s), was ~63 s: G25 fixed.**
  - Run 1: **7/7**. Run 2: **7/7**. Both with every bulk transfer complete and 0 `ERR_PROTO`.
  - Run 3: 3/7. Bulk transfers stalled at 67–87 %, while UDP and small GETs were fine.
- **New finding G26: the daemon doesn't reconnect after losing its sessions.**
  - At +4m10s the G24 logic closed its 4 always-timing-out first hops (as intended). After that there were **no new sessions or path builds at all**, only `no first hop` and endless `Lookup X anonymously` → `cannot lookup X anonymously`, although the nodedb holds 1,089 RCs.
  - `Router::Tick` should call `ConnectToRandomRouters`, which dials directly from known RCs. Where that stops is not yet clear: one hypothesis (pending RC lookups filling `ShouldConnectTo`) was checked and is wrong, because that function counts 0 pending when called for a router that is itself pending.
  - The SNApp log level is now configurable (`LOGLEVEL=debug contrib/server/run-test-server.sh`). Running: a debug-level reproduction.
- **Debug-level reproduction: 4 runs, all 7/7 (28/28)**, 0 `no first hop` at the end. G26 needs a burst of first-hop path timeouts, which mainnet didn't produce this time.
- **G26 diagnostics added**, kept for production:
  - `Router::Tick` warns every 30 s when a client has 0 usable relay sessions: `no usable relay sessions: established= link-pending= target= nodedb= bootstrap=`.
  - `ConnectToRandomRouters` warns `wanted N random router sessions but started none`.
  - Noted for G26: a client's tick removes expired RCs (`router.cpp`, the nodedb `RemoveIf`), and RCs are refreshed only by exploring via connected non-bootstrap peers, so a node with zero sessions also slowly loses its nodedb.
- Running: an 8-run soak (info level) on a fresh SNApp with the new daemon.
- **Soak A (8 runs) reproduced G26 and found G27:**
  - Runs: 4/7, 0/7, 1/7, 1/7, then run 5 **hung for 36 min** in `udp-echo`.
  - The SNApp established only 4 relay sessions in its whole life (all in its first 13 s). They died at +2m46s and +6m55s. The 4 re-dials at 08:47 all "timed out" together at 08:49, and nothing was dialled after that. At 1 h: `0 router connections`, 1,133 RCs.
- **New finding G27: `lokinet_udp_establish` could block forever.**
  - It waited on `promise.get()` for the `EnsurePathTo` callback. That callback can stay parked in `m_PendingServiceLookups`: an existing outbound session that never becomes ready (dead SNApp, G23), or the introset lookup filter swallowing a repeat.
  - The Android helper would hang the same way.
  - **Fix (`lokinet_shared.cpp`):** shared, set-once state and a 30 s `wait_for`, then `ETIMEDOUT` (documented in `lokinet_udp.h`). The other blocking sites in the C API set their promises synchronously on the loop, so they are unaffected.
- **Soak B (diagnostics extended: counted/maker-pending, silent `GotRouterContact`/`DoEstablish` failures):** runs 7, 7, 7, 6, 6, 7, 6 then 0/7. From +37m the warning repeated `counted=4 established=0 link-pending=4 maker-pending=4 target=4`, unchanged for 8+ min.
- **G26 root cause:** `ILinkLayer::Pump()` is the only code that reaps timed-out sessions (pending dials time out 5 s after creation), and it runs only from `Router::TriggerPump()`, i.e. when there is traffic.
  - Once all relay sessions had died there was no traffic, so the dead dials stayed in `m_Pending` indefinitely.
  - `Router::Tick` counts link-pending sessions toward `min-connections`, so the client never dialled again.
  - (Soak A's 08:49 "timeouts" were these dials finally reaped when some other event triggered a pump.)
  - **Fix (`link/server.cpp`):** `ILinkLayer::Tick`, already on a 100 ms timer, now calls `Pump()`.
  - Also noted: the `m_RecentlyClosed` decay in `ILinkLayer::Tick` is inverted (`>= now` erases unexpired entries), but the map is never read, so it has no effect. Left alone.
- Running: soak C (8 runs) with the G26 and G27 fixes.
- **Soak C (G26 and G27 fixes), invalid as a code test because the host uplink was degraded:**
  - Runs 3, 3, 7, 3, 0, 0, 3, 0 /7, with 0 `ERR_PROTO` and 0 G24 closes.
  - The G26 mechanism is verified: 2,833 timed-out dials were reaped and re-dialled (~400 attempts per 10 min, was 0 forever). But only 17 of them connected in 70 min.
  - The host-side clients also failed: NOTREADY after 480 s in runs 4–5, 0 sessions.
  - `ping 1.1.1.1`: 190–2,450 ms RTT, up to 33 % loss. (A large unrelated docker stack (kafka, livekit, coturn, grafana, …) started 31 min before the soak.)
  - To redo on a healthy link. A deterministic G26 test is also worth adding: `docker network disconnect` the SNApp for about 2 min, reconnect it, and require the sessions and introset to come back.
- **Android rebuild with G15, G24–G27 and `lokinet_set_router_connections` (15:09):**
  - All three ABIs OK (`check-elf` OK): `build-android/out/<abi>/liblokinet_helper.so` is 11.1 MB arm64-v8a, 10.1 MB armeabi-v7a, 11.6 MB x86_64, plus 19 licence files.
  - The app's session was not running, so it has **not been notified or recopied yet**.
- New `tools/g26-recovery.sh PROBE SNAPP [OUTAGE]`: disconnects the SNApp container from the docker network (default 150 s), reconnects it, and requires new relay sessions within 300 s and a successful GET afterwards.
- Network healthy again (60 ms, 0 % loss). Running: soak D (8 runs), then `g26-recovery.sh`.
- **Soak D (healthy link, G26 and G27 fixes): 6, 7, 7, 2, 7, 6, 5, 7 /7 = 47/56**, with 0 `ERR_PROTO`.
  - At about +8m the SNApp lost every relay session (warnings `established=0`, run 4 got 2/7) and **recovered by itself**: runs 5–8 scored 7, 6, 5, 7. Before the fix it never recovered. **G26 verified on mainnet.**
- `g26-recovery.sh` first run: the baseline GET passed, the 150 s outage produced 5 no-session warnings. Stopped at the reconnect step at the user's request (see G28), so not yet completed.
- **New finding G28: the tests broke the user's Wi-Fi.**
  - The user's Wi-Fi reloads (13:46–13:55, 14:32, 15:06, 15:13, 15:30 EAT) line up with soak C, soak D and the outage test. The Wi-Fi link stayed up but no site loaded until Wi-Fi was reconnected.
  - It wasn't bandwidth (about 120/60 pkt/s), and host conntrack was fine (514 of 262,144 entries). It was UDP fan-out: in soak C the SNApp made 2,833 dials to 405 distinct relay IPs, and the cold parallel clients made about 12,500 dial events. Mostly unanswered UDP to hundreds of hosts looks like P2P or scan traffic to a small router or the ISP.
  - Made worse by the G26 fix: a client with no working relay replaced each 5 s dial timeout immediately (about 48 new destinations a minute, forever). That is also bad for the app on a phone (battery, mobile networks).
  - **Fix (`router.cpp` Tick):** while a client has no established non-bootstrap relay, dial rounds are spaced 5 s → 10 s → … → 2 min. Any established relay resets this. Logged as `no relay session yet; next dial round in X`.
  - **Verified offline** (SNApp image, `docker run --network none`, warm 1,167-RC nodedb, 4.5 min): rounds at +5, +10, +20, +40, +80 s, then every 2 min. 28 dials in total (22 IPs), about 2 a minute at steady state, was about 48 a minute. `unshare -rn` is blocked by AppArmor on this host, so docker was used instead.
- **Test harness made gentler (G28):**
  - `tools/e2e.sh` now runs the cases sequentially (`PARALLEL=1` restores the old mode).
  - Each case keeps a warm node DB in `E2E_DATA_DIR/<case>` (default `~/.cache/lokinet-e2e`; `none` disables it).
  - `g26-recovery.sh` also uses a warm data dir.
- **No network tests until the user OKs them.**
- Android helper rebuilt with G28 (15:42, 3 ABIs). Daemon and the app's patch file (`0001-lokinet-android.patch`) also include G28.
- `docs/plan/00-findings.md`: G15 closed; G23–G28 added.
- The light real-network check (SNApp start + one sequential e2e + `g26-recovery.sh`, with a ping watchdog that stops everything at >20 % loss or >1 s RTT) is prepared in the scratchpad (`light.sh`). Not run: waiting for the user's explicit OK.

## 2026-11-23

- **G28 correction (the Wi-Fi problem has a local cause):** the user's Wi-Fi card is a Realtek RTL8852BE. The kernel logged `rtw89_8852be: timed out to flush pci txch: 0 / timed out to flush queues` at each of the user's Wi-Fi reloads (11:11, 13:49, 15:13, 15:55 on 11-22).
  - The adapter's TX queue jams: during the light test even `ping` couldn't send for 3.5 min. A Wi-Fi reload resets it.
  - Trigger: bursty multi-destination UDP (this time the 1 MiB echo cases, with both SNApp and client on this laptop). So it is not the router or ISP. The dial backoff is still right for phones.
  - Wi-Fi power save was already off. PCIe ASPM was on (`rtw89_pci disable_aspm_l1/l1ss/clkreq = N`).
  - Suggested workaround, which the user applies with sudo: `/etc/modprobe.d/rtw89.conf` with `options rtw89_pci disable_aspm_l1=y disable_aspm_l1ss=y disable_clkreq=y` and `options rtw89_core disable_ps_mode=y`.
- Light test (11-22 16:19): SNApp up in 4 s (warm). get-reuse 5/5, get-1m OK, echo-1m OK (1 MiB both ways); echo-half stalled at 43 % when the adapter jammed. The watchdog stopped it at 16:25. Clients were ready in 4.8–8.3 s from warm data dirs.
- **Phone available:** Galaxy A35 (SM-A356E), Android 17 / SDK 37, arm64-v8a, on the same Wi-Fi but with its own radio.
  - The arm64 helper runs on the device from `/data/local/tmp` (no loader or link errors; usage message OK).
  - New `tools/phone-e2e.sh SNAPP [ABI]`:
    - runs the helper under `adb shell -T`, driving its JSON pipe from the host;
    - maps its loopback ports with `adb forward` and checks hello/ready, get-reuse, get-1m, echo-1m, close+reopen and a clean exit on stdin EOF. Not UDP: `adb forward` is TCP-only.
- Waiting for the user to apply the rtw89 workaround before any network test.
- rtw89 workaround applied by the user (19:20): `disable_aspm_l1/l1ss/clkreq=Y` active; `disable_ps_mode` waits for a reboot.
- New `tools/light-test.sh OUTDIR [PHONE]`: the light check with a ping watchdog, now in the repo (`/tmp` was wiped by the reboot). Logs go under `~/AndroidStudioProjects/lokinet-test-runs/`.
  - Watchdog fixes after the first try:
    - it now waits for its own `stop_all` before exiting (the exit trap had killed it before `docker stop`);
    - it stops on >=50 % loss, >1 s RTT, or >20 % loss twice in a row (a single 30 % window had stopped the 19:23 run, with no adapter jam).
- **Light test 19:33 (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/light-1123-1933`):**
  - **e2e 6/7**: get-1m, echo-1m, echo-half (1 MiB both ways), udp-160 (2 % loss, median 835 ms), udp-1200 (2 %, 728 ms) and refused all pass. Clients were ready in 2.3–8.8 s.
    - get-reuse failed: all 5 GETs read-timed out. It was the first case, about 3 s after the SNApp came up; likely SNApp warm-up. To recheck.
  - **Outage test:** baseline OK; the 150 s outage gave 5 no-session warnings. After reconnect the SNApp **established 12 relay sessions** (120 timed-out dials).
    - The script reported FAIL only because of a harness bug: `grep -q` under `pipefail` SIGPIPEs `docker logs | sed`, so a match read as failure. Fixed (`grep -c`). The GET-after-recovery step therefore didn't run.
  - **Phone (Galaxy A35, Android 17, helper on-device):** hello OK (protocol 1, 0.9.16-android.1); **ready in 4 s**; get-reuse 5/5 (1.4–5.5 s); get-1m 1 MiB in 28.8 s; echo-1m 1 MiB both ways in 33.9 s, data matches; close+reopen OK.
    - The clean-exit step was cut off by the watchdog.
  - **The adapter jammed again at 19:57** (`rtw89 timed out to flush pci txch`, ping 23.7 s average) while the SNApp served the phone's transfers. So ASPM off makes it rarer but doesn't prevent it.
    - It recovered by itself this time.
    - The laptop's Wi-Fi card cannot reliably carry the SNApp's traffic. Next: route the laptop through the phone (USB tethering) or host the SNApp elsewhere.
- **Laptop now routes through the phone (USB tethering, `enx4a9614991ce7`, metric 100 ahead of `wlo1`).**
- **Light test 20:05 over the tether (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/light-1123-2005-usb`):**
  - **Network:** healthy all run, 376/379 ping windows at 0 % loss (~175 ms RTT), no `rtw89` errors.
  - **e2e 6/7**: get-reuse 5/5 (so the 19:33 failure was not reproducible), echo-1m, echo-half, udp-160 (0.5 % loss, median 862 ms), udp-1200 (0 %, 1069 ms), refused all pass.
    - get-1m failed: G23 on a healthy network (see below).
  - **Outage test PASS**: 150 s outage, 5 no-session warnings, 4 relay sessions after reconnect, first GET failed, second OK.
  - **Phone:** hello, ready in 4 s, get-reuse 5/5 (2.4–7.2 s), get-1m in 53.7 s, echo-1m in 38.6 s with data matching, reopen all PASS.
    - The clean-exit step hung for 45 min. This was a harness bug: the script closed its dup of the coproc's write end but not `H[1]` itself, so the helper never saw EOF. Fixed in `tools/phone-e2e.sh`.
    - Checked separately: the helper exits 1 s after stdin EOF and logs a clean shutdown.
- **G23 diagnosed and fixed:**
  - Sequence: the client sent its intro, and 0.3 s later the SNApp logged `No cached session for T=fceb…`, then `invalidating convotag`, and sent a discard. The client logged `remove convotag … R=1`, then `no cached key after sending intro`, then QUIC `ERR_HANDSHAKE_TIMEOUT`, and the GET got 0 bytes.
  - Cause: a data frame with the new tag beat the intro, whose DH runs on a worker thread and may be on another path.
  - Fix: `Endpoint::HandleHiddenServiceFrame` now drops frames for an unknown tag quietly for 10 s (`m_UnknownTagSince`, pruned in `Tick`) before resetting.
  - Host, daemon (the app patch regenerated) and Android rebuilt.
  - Still open (side issue): when the QUIC handshake failed, the client's TCP socket on the tunnel was not closed. The GET sat until its own 60 s read timeout instead of seeing a reset. To check in the tunnel code.
- **Light test 21:11 with the G23 grace window (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/light-1123-2111-g23`):**
  - **Network:** 78/78 ping windows at 0 % loss, no `rtw89` errors.
  - **e2e 6/7:** get-reuse, get-1m, echo-1m, udp-160 (17.5 % loss), udp-1200 (10 %) and refused passed. echo-half got 0 bytes.
  - **Outage test PASS.** Phone **7/7 PASS**, including clean-exit 1 s after EOF (harness fix confirmed).
  - **The echo-half failure is a second form of G23: the intro was lost, not overtaken.**
    - The client sent its intro (`send intro frame T=fcc6…`); the SNApp never received it.
    - The SNApp dropped the following data frames for the grace period, as designed, then reset the tag.
    - The client sends the intro only once, and gives up on a half-open session only after `connectTimeout` (20 s + 30 s alignment = 50 s), far past the ~10 s QUIC handshake timeout.
  - **Fix:** `OutboundContext::Pump` now regenerates the intro (same tag, new key) when nothing has come back 5 s + 2×path latency after sending it, at most twice. The next outgoing packet (the QUIC retransmit) carries it.
    - The server simply overwrites the session key for the tag.
    - Small risk, accepted: an intro that was only slow, not lost, could see its first key replaced.
  - Daemon and Android helper rebuilt; light rerun started.
- **Light test 21:28 with the intro resend (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/light-1123-2128-reintro`): all pass.**
  - **e2e 7/7:** udp-160 12 % loss (median 735 ms), udp-1200 4 % (795 ms). echo-half took 78 s to become ready, but then passed.
  - **Outage test PASS.** Phone **7/7 PASS**: ready in 8 s, get-1m in 31.6 s, echo-1m in 27.6 s.
  - **Network:** ping 65 windows at 0 % loss, 23 at 10 %, 4 at 20 %; no `rtw89` errors.
  - No intro resends fired and there were no `fugged` or `invalidating convotag` events, so the resend path wasn't exercised this run. It needs to be seen working in a later run.
  - In every outage test the first GET after reconnect fails and the second succeeds (paths and introset still rebuilding). Acceptable; noted.
- **G29 (tunnel hangs when its QUIC connection dies), fixed:**
  - Cause: nothing noticed a lost QUIC connection.
    - TCP clients waiting in `pending_incoming` stayed frozen.
    - Open streams never got their close callbacks.
    - The tunnel kept the dead `Client`, so later connections on the same port also hung.
    - On an established connection, a dead server was only detected by `IDLE_TIMEOUT` (5 min).
  - Fix:
    - `Connection::notify_lost()` is called from `Endpoint::close_connection` (on entering closing) and `start_draining`. It fails every stream with `STREAM_ERROR_CONNECTION_LOST`, then calls the new `on_closed` hook.
    - `TunnelManager` (deferred via the loop) closes the waiting sockets, drops the client and marks the tunnel `lost`. The next accepted connection calls `redial()`: `EnsurePathTo`, then `make_client`, with a 20 s deadline after which the waiting sockets are failed.
    - Client connections advertise a 30 s idle timeout and send a keep-alive every 10 s (`ngtcp2_conn_set_keep_alive_timeout`). Servers keep 5 min, so stock clients without keep-alive are unaffected.
  - Tests (probe, `--count N --reuse`):
    - SNApp unreachable: every GET now ends in 10–20 s (was 60 s read timeout).
    - SNApp restarted mid-run (`g29e`): the dead connection was detected after 32 s (was 5 min, `g29d`). GETs during the restart failed in 10 s each; the tunnel redialed and GETs 6–19 all passed.
  - Also: the "not dialling" log from G26 lowered to debug (it logged ~12 lines/s).
- **Test-method notes:**
  - `docker pause` on the SNApp for 45 s trips lokinet's deadlock detector on unpause (abort, exit 139). Use `docker network disconnect` or `docker restart`.
  - In one `network disconnect` outage (g29c, SNApp only 20 s old), the SNApp didn't re-establish relay sessions within 4 min after reconnect: each dial round timed out, and 157.90.226.160 answered with intro acks that failed to decrypt. Earlier outage tests recovered. To recheck; possibly NAT/conntrack state from the reconnect.
- **Light test 22:22 with G29 (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/light-1123-2222-g29`):**
  - **e2e 7/7.** Outage test PASS; the first request after reconnect also succeeded this time.
  - **Phone 5/7:** echo-1m stalled at 849 KB and the reopen failed. The phone's own lokinet path had died ("waited for 30.025s and path looks dead", introset publishes timing out).
    - The idle HTTP tunnel was marked lost at that moment, and the reopen's handshake failed in 10 s (fast failure, as intended).
  - **Phone rerun alone: 7/7 PASS** (get-1m 38.5 s, echo-1m 40.8 s). The idle HTTP tunnel survived the 40 s echo with no "lost" event, so the 10 s keep-alive keeps idle tunnels up.

## 2026-11-24 (Phase 6 continued)

- **Hop-count matrix (6.6), new `tools/hops-matrix.sh`** (`/home/ian-muyala/AndroidStudioProjects/lokinet-test-runs/hops-1123-2253`). One sample per cell, over the USB tether (baseline ping 1.1.1.1 ≈ 175 ms). UDP 100 × 160 B; GET time to first byte ×5 on one tunnel.

  | Server hops | Client hops | UDP loss | UDP RTT min / median / p95 (ms) | GET TTFB (ms): first, then the rest |
  |---|---|---|---|---|
  | 4 | 4 | 4 % | 979 / 993 / 1057 | 7039, then ~1.2 s |
  | 4 | 2 | 4 % | 442 / 737 / 846 | 3976, then ~1.5 s |
  | 2 | 4 | 0 % | 441 / 459 / 510 | 4103, then ~1.1 s |
  | 2 | 2 | 0 % | 385 / 397 / 419 | 4587, then ~1.1 s |
  | 1 | 4 | 0 % | 390 / 403 / 422 | 5844, then ~1.5 s |
  | 1 | 2 | 1 % | 383 / 397 / 614 | 3139, then ~0.9 s |
  | any | 1 | — | fails | fails |

  - **Client hops = 1 cannot work in 0.9:** a one-hop path must end at the SNApp's intro router, which must also be a first hop we are connected to ("has no first hop candidate", then a half-open session). Minimum client setting: 2.
  - **Server hops dominate:** going 4 → 2 on the server roughly halves the RTT. With server 1–2 and client 2–4 the median is ~400 ms, of which ~175 ms is this uplink (phone tether) alone.
  - The 300 ms go criterion looks reachable only with server hops ≤ 2 and a good uplink. Needs repeats at other times of day, and a run from the phone on Wi-Fi and on mobile data.
- **New `tools/helper-e2e.py`:** Phase 6.4 checks 4 (100 sequential GETs), 5 (16 parallel 1 MiB downloads), 6 (5 min idle, then reuse), 12 (`network_changed` mid-download) and 11 (SNApp restart, same port), through the host helper. Running.
- **Phase 2 started with the parts that need no rebuild:**
  - **2.6 hardening, confirmed on all three Android ABIs of the helper** with `llvm-readelf`: `BIND_NOW` (`-z now`), `GNU_RELRO`, `GNU_STACK` RW (not executable), `_FORTIFY_SOURCE` (`__*_chk` imports) and the stack protector (`__stack_chk_fail`). All come from the NDK r30 defaults; nothing to add.
  - **2.4 asserts:** 97 `assert(...)` in `llarp/`, `helper/`. None has side effects (each checks a plain expression), so release builds (`NDEBUG`) lose nothing.
    - Asserts on network input: `dht/messages/pubintro.cpp:101` and `service/endpoint.cpp:1128` check locally built messages, so they're fine.
    - `service/outbound_context.cpp:66` (`not introset.intros.empty()`) guards a remote introset. An empty one would dereference `intros.begin()`. But it is unreachable: `IntroSet::IsExpired` is `GetNewestIntroExpiration() < now`, so an introset without intros is expired, and `Endpoint::OnLookup` rejects it before `PutNewOutboundContext`. No change.
- **`tools/helper-e2e.py` run 1 (host helper, server hops 4):**

  | # | Check | Result |
  |---|---|---|
  | 4 | 100 sequential GETs, each on a fresh connection, same port | **PASS** 100/100, median 2.11 s, p95 5.47 s |
  | 5 | 16 parallel 1 MiB downloads | **PASS** 16/16 in 299 s (0.43 Mbit/s aggregate) |
  | 6 | idle 5 min, then GET | **PASS** 1.4 s (QUIC keep-alive held the tunnel) |
  | 12 | `network_changed` mid-download, then GET on the same port | **PASS** GET OK 10.6 s after; the in-flight 1 MiB download also completed |
  | 11 | SNApp restart, then GETs on the same port | **FAIL** first OK 102 s after the restart (target 60 s) |

  - **Check 11 breakdown:**
    - The idle timeout noticed the dead connection after 30 s.
    - Each redial then got the *same* convo tag back: the client's outbound context was still `ReadyToSend`. Every handshake timed out (10 s each) until the SNApp's discard finally arrived, 60 s later.
  - **Fix (part of G29):**
    - New `EndpointBase::ForgetConvoTag` (no-op by default; `service::Endpoint` retires the outbound context using the tag, as `TickRemoteSessions` does, and erases the session).
    - The tunnel calls it when its connection is lost with the peer silent (handshake never completed, or idle timeout; `Connection::idle_expired`). The redial therefore builds a fresh session.
    - Explicit remote closes keep the session.
  - **Check 11 rerun: PASS, first OK GET 36 s after the restart** (30 s idle timeout, then ~3 s for a new session and handshake).
- Daemon and Android helper rebuilt; light + phone regression running.
- **Light test 23:40 with the session-forget fix (`light-1124-…-forget`): all pass.**
  - e2e 7/7: udp-160 5 % loss (median 714 ms), udp-1200 0 % (1308 ms). Three clients took 80–103 s to become ready (cold-ish bootstrap variance, G12); the others 1.8–2.8 s.
  - Outage test PASS. Phone 7/7: ready in 3 s, get-1m 28.3 s, echo-1m 38.4 s.
- New `docs/plan/e2e-results.md`: host checks 1–12, device checks, hop matrix, and what is still unmeasured.
- **Phase 2.1–2.3 done (warnings):**
  - **Baseline** in `docs/plan/warnings-baseline.txt` (host GCC 15 debug with `-DWARN_DEPRECATED=ON`; full rebuild of the project sources).
    - Project sources: 9 warnings (7 implicit `this` capture via `[=]`, 1 deprecated `huint128_t::ToV6`, 1 unused using-declaration).
    - Via headers: 116 × `oxenc/variant.h` deprecation and 95 × `<ciso646>` (H5).
    - NDK clang: 1 unused lambda capture. Release with FORTIFY: 5 ignored `write()` results in the helper.
  - **Fixes:**
    - `[=]` → `[=, this]` (config.cpp ×6, endpoint.cpp).
    - `ToV6` → `net::HUIntToIn6` + `assign` (dns/message.cpp).
    - Removed an unused `using std::placeholders::_1` (relay_commit.cpp) and the unused `error_handler` capture (quic/tunnel.cpp; uvw `once()` returns a non-owning handle and `tcp.clear()` removes the handler anyway).
    - Dropped `<ciso646>` (annotations.hpp).
    - `oxenc/variant.h` → `<variant>` and `var::` → `std::` (28 uses, 13 files; the header was only `namespace var = std;`).
    - Helper: a looping `write_stderr` for logs and usage; `[[maybe_unused]]` on the wake-pipe write.
  - **Result:** 0 warnings on host GCC debug and release and on NDK clang for all 3 ABIs.
  - **2.3 `WARNINGS_AS_ERRORS`:** the option existed but did nothing.
    - It now adds `-Werror` after `add_subdirectory(external)`, so only this project's targets get it.
    - oxen-mq has its own option of the same name; `-Werror` is stripped from its target.
    - Turned on in `contrib/host.sh` and `contrib/android-configure.sh`. Host debug and release and all 3 ABIs build with it. ngtcp2 keeps only the existing global `-Werror=vla`.
  - Daemon rebuilt (patch regenerated); light + phone regression running.
- **Regression after the warning fixes (`light-1124-0035-werror`): all pass.** e2e 7/7, outage test PASS, phone 7/7.
  - Several host clients took 28–78 s to become ready, against 2–3 s earlier. Their logs show relay sessions up within 1 s, then mainnet path builds timing out ("no path was built"): network conditions around 00:40, not this code.
- **2.5 sanitizers:**
  - `host.sh asan` failed at the first static library: `/usr/bin/ar: invalid option -- 'n'`.
    - Cause: the `XSAN` block in `CMakeLists.txt` appended `-fsanitize=… -fno-omit-frame-pointer` to `CMAKE_STATIC_LINKER_FLAGS_DEBUG` too, which `ar` parses as its own options. Fixed by dropping `STATIC` from that loop; archives need no sanitizer flags.
  - ASan+UBSan build OK. Running the e2e cases with the ASan probe.
- **2.5 ASan + UBSan (e2e cases with the ASan probe, `asan-1124-0053`):** 7/7 pass functionally. **No ASan memory errors and no UBSan reports.** LeakSanitizer reported at exit in every process:
  - **Fixed:**
    - `lokinet_context_start` stored `lokinet_get_netid()` (a `strdup` for C callers) in a `std::string`, leaking 8 B per start. It now uses `NetID::DefaultValue().ToString()`.
    - Probe: the UDP packet buffer is now freed (test tool only).
    - `call_every` cycles: each repeater owns its timer and the timer's listener owns the repeater, so 28 timers survived the loop. `Loop::stop()` now `clear()`s every handle's listeners before `close()`.
  - **Remaining, recorded (G30):** one shutdown-only object graph (service endpoint → outbound contexts → paths, introsets, RCs, queues), ~180–290 KB, reachable only through `shared_ptr` cycles once the context is freed.
    - Bounded and freed by process exit. The helper creates one context per process, so there is no runtime growth.
    - Not suppressed (any suppression would have to match core functions like `Path::Path`). Run sanitizer checks with `detect_leaks=0` unless hunting these.
- TSan build started.
- **2.5 ThreadSanitizer** (probe get + udp-echo, helper with `network_changed`): first run **805 reports**.
  - **Noise:** nearly all came from oxenmq handing jobs between proxy and worker threads over zmq inproc sockets, a happens-before edge TSan can't see.
    - Under TSan builds only, `Router::QueueWork`/`QueueDiskIO` now wrap each job (`tsan_handoff`): `__tsan_release` on submit, `__tsan_acquire` before running, and the captures are destroyed on the worker. It is a no-op otherwise.
    - `contrib/sanitizer-suppressions.txt` covers only oxenmq's internals (`race:oxenmq::`, `race:oxenc::bt_serialize`).
    - Result: 12 reports in 4 groups, all real.
  - **Real races fixed (G31):**
    1. `Context::CloseAsync` posted the shutdown *before* creating `closeWaiter`. If the loop finished first, `Run()` saw no waiter and `lokinet_context_stop`'s `Wait()` blocked forever (possible hang on exit). The waiter is now created first.
    2. `lokinet_context_start` polled `IsUp()` from the caller's thread while the loop thread assigned `router` in `Setup()`. The runner now signals start through `call_soon` (which runs only inside the running loop) or on failure, and the caller waits on that.
    3. `lokinet_status` / `lokinet_wait_for_ready` called `Endpoint::IsReady()` (and `LooksAlive`) from the caller's thread. Meanwhile the loop thread clears and refills the introset's intro vector in `RegenAndPublishIntroSet`, a possible use-after-free; the helper polls this every 500 ms.
       - New `lokinet_context::on_loop(f, timeout)` runs `f` on the loop thread and returns its result (direct when already on it; nullopt if the loop doesn't answer in 5 s). Status and readiness are evaluated there.
  - **Rerun: 0 TSan reports.** Release check 12 (`network_changed`): PASS ×2 (3.7 s, 5.5 s, download completed). Under TSan it was slower (34–39 s), which is TSan overhead.
- Full rebuild (host, daemon, Android) and light + phone regression running.
- **Regression after all Phase 2 fixes (`light-1124-…-san`): all pass.** e2e 7/7 (udp-160 0 % loss, median ~545 ms), outage test PASS, phone 7/7 (clean exit 0 s).
- **Phase 2 checklist:**
  - [x] Baseline warnings file saved
  - [x] All ABIs and host build with warnings as errors
  - [x] ASan/UBSan clean (0 memory errors, 0 UBSan); leaks triaged (G30)
  - [x] TSan triaged (0 reports after the G31 fixes plus oxenmq hand-off annotation)
  - [x] Hardening flags confirmed
  - [x] Patch hunks: only warning, assert, sanitizer and race fixes (plus G23/G29 from Phase 6)
- **New `tools/soak.py` (6.7), using the host helper:**
  - A GET every 60 s on one tunnel port.
  - A 20 min UDP stream (160 B / 20 ms) through the helper's UDP relay, at minutes 10–30.
  - SNApp `docker restart` at 60 min and `network_changed` at 90 min.
  - Helper RSS and fd count every minute.
  - Pass: helper alive; last-30-min RSS within 25 % and fds within +5 of the 15–45 min medians; a GET OK within 5 min after the restart and after network_changed.
  - Smoke run (3 min): fine; helper ~15 MB RSS, 53 fds. **2 h soak running** (started 01:40).
- **Soak (1124-0138) found G32 (server-side, S1).**
  - Minutes 0–53: every GET OK; UDP stream 10–30 ~0.5 % loss, median ~640–760 ms; RSS ~20–22 MB, 59–60 fds.
  - Minute 54: the SNApp's path the client was using died; the client's QUIC conn idled out (30 s) and the session was forgotten (G29), as designed.
  - Minutes 55–60: the helper redialled every minute; the SNApp logged "auth okay" for each new tag, but its QUIC handshake replies went out on the **old** tag (lowest RTT in `GetBestConvoTagFor`), so every handshake timed out. The SNApp's own sends kept the dead tag from expiring, so it would not have healed by itself. The minute-60 `docker restart` cleared it (GET OK at +1 min).
  - Fix: `GetBestConvoTagFor` skips inbound tags that last received > 15 s before the remote's newest one. Daemon and helper rebuilding; regression (check 11 + a forced session drop) to follow, then a second soak.
- **Soak 1124-0138 result: PASS** (120/120 min, helper alive; GETs 113/120, the 7 misses are G32; UDP 1.3 % loss; restart → +1 min, network_changed → +0 min; RSS 19.6 → 23.9 MB by min 90, then flat; fds 60).
- **G32 deployed; new test `tools/g32-retag.py`** (drop the client's session while the SNApp stays up, then time the recovery). Two modes:
  - `net`: cut the SNApp's network for 45 s.
    - Result: 2/3 rounds.
    - The slow part is the SNApp's own outage recovery: after a network cut it needed up to ~4 min to re-link and republish (G26 territory).
    - No stale-tag handshake timeouts.
  - `stop`: SIGSTOP the helper for 45 s (like a phone waking from deep sleep).
    - Round 1 recovered in 30 s.
    - Round 2 **crashed the SNApp** (exit 139) on the resumed client's first stale packet: **G33**.
- **G33 (S1, upstream bug):** `ngtcp2_accept` returns `NGTCP2_ERR_*`, but the server checked for `-1` / `1`. So a non-Initial packet for an unknown CID ran on with an uninitialised header, and the daemon crashed. Fixed in `quic/server.cpp` (and the matching version-negotiation check in `quic/endpoint.cpp`). Daemon rebuilt and SNApp redeployed; `stop` test rerunning (4 rounds).
- **G33 fix verified:** `g32-retag.py stop` **4/4 PASS**, recovering 30–33 s after resume (= the client's 30 s QUIC idle timeout plus one redial). The SNApp stayed up with no handshake timeouts.
- **Regression with the G32 + G33 daemon (`light-1124-0413-g33`): all pass.**
  - e2e 7/7.
  - udp-160 lost 35.5 % once. Three reruns lost 0 / 0 / 0.5 %, median 505–716 ms, so it was a path effect.
  - Outage test PASS.
  - Phone 7/7 (Android helpers rebuilt).
- Repeat 2 h soak started against the fixed SNApp.
- **Repeat soak (1124-0424-g33, G32 + G33 SNApp): connectivity PASS, RSS criterion FAIL (marginal).**
  - Helper alive throughout; GETs 117/120: minute 60 (the restart itself) plus single misses at 66 and 81. UDP 1.8 % loss. Restart → +1 min, network_changed → +0 min. fds 60.
  - RSS: median 23.8 MB (15–45) → 30.2 MB (last 30), +27 % against a 25 % limit.
    - The growth is step-wise at events (UDP stream start, restart plus redials at 61–75, network_changed) and flat between them (100–119: +0.3 MB).
    - Leak check running: 20 forced session drops (`g32-retag.py stop`, RSS logged per round).
- **RSS growth investigation (repeat soak +27 %):**
  - `g32-retag.py stop`, 20 forced session drops on the host: 20/20 recovered (typically ~30 s), but RSS rose 16.8 → 29.8 MB, about 0.65 MB per drop.
  - Temporary `LOKINET_STATS` diagnostic: every endpoint container stays bounded (1 remote session, 0 dead, 1 convo tag, 4–10 paths, nodedb ~1 080). Only `m_ServiceLookupFails` grows, by ~2 small entries per drop. glibc main-arena heap in use: 3.3 → 4.9 MB.
  - Same run with `MALLOC_ARENA_MAX=1`: RSS 15.4 → 18.2 MB and flattening (vs 16.5 → 25.7 MB with default arenas).
  - So: most host RSS growth is glibc per-thread-arena fragmentation (oxenmq worker threads), not retained objects. It does not carry over to Android's allocator. Measuring on the phone (12 drops).
- **Phone, 12 forced drops: RSS 11.7 → 14.6 MB peak, 13.5 MB at the end; 12/12 recovered.** No leak on Android. Host growth = glibc arenas. Temporary diagnostic removed; patch regenerated (no DIAG hunks).
- `tools/g32-retag.py` now also runs on the phone (`ADB=1`) and logs RSS per round.
- **Device UDP covered:** `lokinet-probe` (arm64) on the phone.
  - 4/4 hops: median 601 ms (160 B), 807 ms (1200 B), 1 % loss (one run 15 %).
  - 2 server hops / 2 client hops: median 443 ms, 0 % loss.
  - Phone baseline to 1.1.1.1 is ~175 ms. SNApp restored to 4 hops.
- **Go/no-go written (`docs/plan/go-no-go.md`):** device TCP + UDP met; soak met after G32/G33; UDP median < 300 ms **not met** (best 443 ms). Recommendation: 2/2 hops for the real-time path, with the options listed. Waiting on the user's decision before Phase 7.
- **Corrections.** The soak was wrongly ticked as met: run 2 failed RSS, and the ASan and device soaks the plan asks for were not run. "Not a leak" was too strong: live heap still rises ~0.15 MB per drop with one arena. "G33 caused the `docker pause` crashes" and the crash mechanism itself are inferred from code plus before/after runs (no core dump).
- **Reconnect time (client).** Redial retries at 6 s and 12 s, plus a liveness probe for new requests on a quiet tunnel. Freeze test: retries only 9–38 s (6 rounds, median 16); with the first probe 11–13 s but one 65 s; stream-progress probe 10–31 s (10 rounds, median 11, only 2 losses found by the probe). Review then found and fixed: late lookup failure left the tunnel stuck `redialing`; probe could kill healthy connections (refused port, slow backend, no free streams). Retest pending.
- **Reconnect retest (fixed retries + probe), host:** `probe-false-positive.py` PASS (silent, refused, idle; 0 probe kills; a backend that never accepts is not covered). Freeze test 10/10: 10-15 s in nine rounds, 37 s in one, median 13.5 s (before: ~30 s). The probe declared 2 of the losses. RSS again rose, 16.8 -> 24.5 MB over 10 drops (unexplained, see Corrections). Next: daemon, patch, Android rebuild, regression, phone freeze test.
- **Reconnect change delivered:** daemon (09:37), the app patch and Android helpers (09:39) rebuilt with it. `light-1124-0934-redial`: e2e 7/7, outage test PASS, phone 7/7. Two cases were slow to become ready (78 s, 79 s; seen before).
- **Phone freeze test 10/10** (`phone-redial-1124-0934`): 11-12 s in eight rounds, plus 27 s and 35 s; median 11 s (before: 30-32 s in 11 of 12 rounds, 166 s in one). Probe declared 1 loss. RSS 11.2 -> 11.4 MB (10.1-12.0). VmRSS excludes memory Android has swapped to zram, so this alone does not rule out a leak.
- **Memory, G34/G35.** ASan heap dumps over 20 forced reconnects: live heap 2.9 -> 4.0 MB before the G34 fix, 2.5 -> 3.7 MB after. Cycle fixed (send queues 14 -> 4 peak). I first judged it a failure because context blocks still grew; those are pinned by weak references until the 20 min path lifetime ends. Release RSS unchanged over 20 rounds. G35 (use-after-free in `AddReadyHook`, found by reading, never observed) fixed, untested. Running: 60 release rounds (~1 h) to see whether RSS levels off. Do not copy the 09:39 helpers into the app (no G34/G35 fix).
- **60 freeze rounds, release build with G34 + G35 (`g34-long-*`): 60/60 recovered (median 12 s, max 34 s, 4 over 20 s). RSS levels off:** 18.0 MB at round 3, ~26 MB at round 20, then 25.1-28.6 MB in sampled rounds to round 60 (final 27.2 MB). Consistent with paths being kept for their 20 min lifetime. No 60-round run exists without G34, so this does not show how much G34 itself contributed. The soak's 25 % limit compares minutes 15-45 with the last 30 and may still trip on this ramp.
- 2 h ASan soak started (quarantine makes its RSS figure meaningless; what counts is sanitizer reports, crash, recovery).
- **2 h ASan soak (`soak-asan-1124-1245`): PASS.** 0 ASan/UBSan reports, helper alive, GETs 119/120 (the miss is the SNApp restart minute), UDP 1.9 % loss, restart +1 min, network_changed +0 min, fds 54 -> 58. RSS figure not meaningful under ASan. Limits: only one redial in the log, so it says little about G35, and leak detection was off. No log so far shows whether a ready timer ever outlived its context.
- `tools/soak.py` has a phone mode (`ADB=1`, `UDP_BRIDGE=`) with `tools/udp-bridge.c` carrying UDP over `adb forward`; bridge checked on the laptop only (500/500 paced), phone run not done.
- Daemon/patch/Android rebuild with G34/G35 started, stopped by Claude Code for low memory during the daemon compile; not restarted.
- Rebuilt with `JOBS=2` (21:48): daemon, patch, Android helpers with G34 + G35.
- **G35 test (ASan, temporary timer log) was void: 0/12**, no GET ever worked because the SNApp was broken (G36). `g32-retag.py` printed "warm GET ok" after a timeout; fixed, it now aborts.
- **G36 (S1, upstream):** see findings. `time_now_ms()` stops during suspend. Found because the laptop slept 15:12-20:50. SNApp log saved as `lokinet-test-runs/snapp-suspend.log`. Fixed with `CLOCK_BOOTTIME`; simulated wake-up passes; real suspend not tested. Rebuild, redeploy and regression running.
- **Regression with G36 (`light-1124-2335-g36`): e2e 7/7, outage PASS, phone 7/7**; one 81 s ready time, UDP median 1.0-1.1 s on the host (higher than usual, cause unknown).
- **G35 reassessed (`g35-asan-1124-2350`, 12/12 recovered, 0 ASan reports):** the ready timer never fired in 24 sessions because `TimeLeft()` is negative. So S1 was wrong, and my weak-reference fix would have leaked ~3.6 KB per session. Timer removed. Reconnects in that run were slower than before (median ~21 s, max 144 s; ASan build, and a different time of day).
- Chain running: rebuild, regression, 6 ASan freeze rounds, 2 h phone soak; stops at the first failure.
- **Chain finished.** Rebuild 00:13-00:14 (G34, G36, new G35). Regression `light-1125-0014-g35b`: e2e 7/7, outage PASS, phone 7/7 (slow spots: 79 s ready once, echo-1m 134 s, UDP loss 6.5 % / 9 %). ASan freeze 6/6, 0 reports, 10-34 s. **Phone soak PASS** (details in e2e-results.md).
- Reconnect A/B running: pre-G36 vs current release helper, alternating, 15 rounds each, because tonight's ASan rounds were slower (median ~21 s vs 12 s).
- **Reconnect A/B (`ab-1125-0236`, release helpers, alternating blocks of 5, same SNApp): no slowdown found.** Pre-G36: 15/15, median 11 s (10-31, 2 over 20 s). Current: 15/15, median 12 s (9-30, 2 over 20 s). The slower ASan rounds were not reproduced on release; cause not isolated (ASan or the network then). Covers the helper only; the SNApp ran the new daemon for both.
- Open: real suspend test for G36 (laptop and phone), host release soak rerun (RSS), CPU/battery, mobile data, 2/2 hops decision, WebSocket and TURN backends.
- **Real laptop suspend test for G36 started (2026-11-25 05:15, `suspend-1125`, new `tools/suspend-test.py`).** Watches the SNApp, the current helper and a pre-G36 helper (control) across a user-triggered suspend. Correction: I had said a 10 min suspend was enough. Introsets are valid 20 min (`EncryptedIntroSet::IsExpired`), so a 10 min lag can pass even with the bug; the suspend must be well over 20 min (asked for 30+).
- **Suspend test 1 (`suspend-1125`, 44.5 min sleep, 09:45:51-10:30:20).** Current helper: 20 confirmed publishes after the wake, first +11 s. Pre-G36 helper (control): 52 attempts, 0 confirmed. So G36 is verified on the client through a real suspend. **The SNApp daemon crashed at the wake (exit 139): G37, a regression from G36** (watchdog `LooksAlive` used the clock that now jumps). So the tunnels had nothing to reach; no GET result.
- **G37 fixed, rebuilt 10:57-11:03 (daemon, patch, host release, Android).** Offline: old daemon died on the 4th simulated wake-up, new 60/60; watchdog still fires 31 s after a forced hang. Regression (light-test) not run on this build. Helpers (sha256 5e4b493b0b33 / 2cf360b8ff4e / 90346a47283a).
- Second real-suspend run (`suspend-1125b`) started; needs the user to suspend 30+ min.
- **Suspend test 2 (`suspend-1125b`, 45.8 min, 11:08:53-11:54:43): PASS on one wake.** SNApp survived (Timeskip logged, network reset), 22 confirmed publishes in 20 min, first at 11:54:49. Current helper: open tunnel OK at +10 s, 15 confirmed. Fresh helper: GET OK at +66 s. Control (pre-G36): 0 confirmed, but its GET also worked (+46 s), so GETs do not separate old from new; publishing does. The tool polls old after new, so 10 s vs 46 s is not a comparison; its "network back 35 s" is when the check ran, not when the network returned (a GET worked at +10 s).
- Open: regression on the G37 build, audit for other code that assumes no clock jump, phone deep sleep, host release soak, CPU/battery, mobile data, 2/2 hops, WebSocket and TURN.
- **Clock audit (2026-11-25).** Read every use of `time_now_ms()`, `Now()`, `steady_clock` in `llarp`, `helper` and the daemon. Two more G36 regressions, reproduced offline on the G37 helper: **G38** (relay DB flushed once per missed 5 min: ~42,000 writes after a 3 h sleep) and **G39** (after > 4 h every relay looked up and deleted, also from disk: 1152 -> 4 files). Both fixed; 3/8/24 h sleeps now give one flush and lose nothing. G40, G41: found, not changed. The rest only makes things expire after a sleep, which is wanted. Audit is by reading; offline tests cover G37-G39 only. The awake-only purge (4 h awake) itself not run.
- Regression chain started (daemon, Android, host, ASan; offline daemon wake test; light-test; ASan freeze; ASan live wake with 4 simulated suspends).
- **Chain stopped by Claude Code for low memory at ~13:09 (not a failure; VMware guests hold the RAM).** Done: all builds (daemon 12:41, Android 12:49-12:53, host, ASan 13:00), offline daemon wake test 30/30. The light regression was running; see its log. ASan freeze and ASan live wake not run. Not restarted.
- Cut off mid outage test (SNApp left off the bridge network; reconnected by hand 13:1x). e2e before that: 7/7 (one 80 s ready).
- Restarted 13:17 after the user stopped the VMware VMs (7.4 GB free): light regression, ASan freeze, ASan live wake (no rebuild). SNApp had recovered from the cut-off outage test by 13:13 (first publish seen).
- **Regression `light-1125-1316-g39`: NOT clean.** e2e 6/7 (first request of `get-reuse` failed after 13 s: intro and its resend never reached the SNApp, "No cached session" 3x; redial OK), slow ready 147 s and 80 s (path builds timing out). Outage PASS, phone 7/7. First e2e failure since the re-intro fix; not attributed. Running: fresh-start A/B pre-G36 vs current (20 each, alternating), then ASan freeze and ASan live wake.
- **Fresh-start A/B (`fresh-ab-1125-1331`, 20 each, alternating, same warm DB and SNApp):** pre-G36 20/20 OK, ready median 2.6 s (2 over 20 s, max 105); current 19/20, median 3.1 s (2 over 20 s, max 78). The current build's one failure is the same lost-intro timeout as the e2e failure. Lost intros also occur before G36 (6/176 vs 4/69 sessions, mixed kinds of run), so not shown to come from the clock fixes, and 20 runs cannot exclude a small effect. Filed as **G42**: the G23 resend never rescued one.
- **ASan freeze (`g39-asan-1125-1344`): 6/6, 0 reports, 11-31 s. ASan live wake (`g39-asan-wake-1125-1350`): 4/4 recovered, 0 reports, helper alive, published 3 s after the last jump.** Recovery 96, 173, 81, 37 s: the first three ran on a clock hours behind (test artefact: not realistic), the last included a lost intro (G42); the real suspend recovered in 10 s. The tool's `confirmed_after_true_time=0` counted from the wrong moment.
- **Regression summary (G36-G39 build): e2e 6/7, outage PASS, phone 7/7, ASan 2/2 clean. Not a clean pass: one e2e failure, explained by G42.**
- **G42 fixed (client only, `outbound_context.cpp/.hpp`).** Same-frame resend. Temporary switches (drop first intro / force resends) removed. Tests with them: `g42-drop-*` old 1/10 vs first version 10/10; `g42-early-*` first version 0/15 on healthy sessions (new key, mismatch), so replaced; final `g42-same-early` 15/15, `g42-same-drop` 7/7. Rebuild + regression chain started.
- **G42 regression chain PASS (`light-1125-1500-g42`, `g42-asan-1125-1514`, `g42-asan-wake-1125-1520`).** Daemon wake test 30/30; e2e 7/7 (slow ready 103 s and 79 s); outage PASS; phone 7/7; ASan freeze 6/6, 0 reports, 11-27 s; ASan live wake 4/4, 0 reports, 5/12/102/12 s (jumps 1-3 on a stale clock). 3 unforced lost or late intros, all rescued (0 handshake timeouts). Builds: daemon 14:54, Android 14:56, the app patch, host, ASan. Helpers sha256 0372f0b4fe73 / f6090e1c708f / d66d7daac423, daemon 3e6d73e924e9. SNApp on this daemon.
- (slow starts: fixed, G43) Open next: phone deep sleep, host release soak, CPU/battery, mobile data, WebSocket and TURN, 2/2 hops, G40, G41.
- **G43 (S2, upstream): slow starts, root cause found.** `OutboundMessageHandler::QueueOutboundMessage` queues a message but never triggers the pump that sends it. Path builds and DHT messages to relays depend on unrelated traffic. If all relay handshakes finish before the first build, nothing is sent until the sessions time out (~25 s) and their close packet runs the pump; after the re-dial the same can happen again (28/52/78/103 s). Path traffic triggers the pump itself, so it was not affected. G40 (link keepalive never fires) makes it worse: a 5 s ping would have bounded the stall. Fix: one `TriggerPump()`.
  - Saved logs: every slow start had all sessions up before the first build (necessary, not sufficient: a few such starts were fast).
  - First idea (kernel socket not read) was wrong: Recv-Q stayed 0 (`ss-watch-1125`).
  - A/B (`g43-ab-1125`, 40 each, alternating): old 3 slow (64-95 s), fixed 0 (max 4.1 s). GET old 40/40, fixed 39/40; the failure is a lost intro (SNApp saw neither copy: both copies went down the same path), i.e. G42, whose resend does not rescue a bad path.
  - Forced (`g43-force`, temporary switches, same binary, first build held so links are quiet): without fix 6/10 stalled (28-35 s), with fix 0/10. A first version of this test was void (hold in the wrong place, `g43-force-void`). Switches removed.
- Rebuild + regression chain (chain3) started.
- **Chain3 (`light-1125-2318-g43`): stopped at the phone test because the user unplugged the phone at 23:28:03 (confirmed); not a product failure, phone test not passed.** Before that: daemon wake test 30/30; e2e 7/7, every ready time 1.8-3.3 s (no slow start); outage PASS; phone ready/get-reuse/get-1m PASS. UDP loss 12 % in both UDP cases and slow 1 MB transfers (71 s, 95 s): not attributed. Builds 23:14 (daemon f1137db7f7c7; helpers f433bafd9766 / 2ea7eeeacbe6 / 1b3e042868ac). ASan freeze + wake running over Wi-Fi. To do: phone rerun, UDP/throughput A/B old vs new helper.
- **G43 regression: PASS, in pieces.** Daemon wake 30/30; e2e 7/7 (ready 1.8-3.3 s); outage PASS; phone 7/7 on rerun (ready 2 s); ASan live wake 4/4, 0 reports (10-34 s); ASan freeze aborted once (0/6: it ran across the unplug at 23:28:03 and tethering back at 23:29:15, SNApp unreachable until 23:32), rerun `g43-asan-1125-2356` 6/6, 0 reports (12-17 s, one 49 s, not explained).
- **UDP/1 MB A/B old vs G43 helper (`udp-ab-g43`, `udp-ab-g43b`, 8 + 14 rounds each): no difference shown.** UDP loss median 2.0 % both (p 0.85), RTT 757 vs 783 ms (p 0.63), 1 MB GET 42 vs 46 s (p 0.42); runs over 20 % loss old 2, new 4; failed GETs old 2, new 3. Both helpers against the G43 daemon, so the daemon side is not A/B tested for this. 00:20-00:23: client and SNApp lost the network together (28 SNApp paths dead in one minute), 1 old + 2 new starts fully failed. My idea that the SNApp drops out on a 20 min path cycle is not supported (no dropout at 00:00); the 23:39 spell is unexplained.
- **Seen, not studied: SNApp recovery after a network change or blip is slow** (no confirmed publish 23:28-23:32 and 00:21-00:23, relay links re-dialled 5-18 times a minute for 4-6 min). Old daemon not compared. Docker NAT keeping old mappings is one possible cause, not checked (needs root).
- Deliverables: helpers 23:14 (f433bafd9766 / 2ea7eeeacbe6 / 1b3e042868ac), daemon 23:14 (f1137db7f7c7, running on the SNApp), the app patch 23:08.
- **G44 (S2, upstream relay rule + our link bug): slow recovery after our public address changes, root cause found (2026-11-26).** Source: SNApp log of the 00:20 drop (21:20 UTC) and the 23:28 unplug.
  - A relay keeps an inbound link from a client (non-relay) for `DefaultLinkSessionLifetime` = 5 min after the last packet (`iwp/session.cpp` `TimedOut`), and `ILinkLayer::MapAddr` (`link/server.cpp:236`, "too many session") closes any second link from the same identity. After our address changes, the old links stay alive on the relays but can't reach us, so every re-dial to a relay we used before is ACKed and closed within milliseconds, until the old link expires. Log: wfq and sbjhc re-dialled and closed 15x each, 21:21:02-21:25:24 (4m22s); 7 relays did the same 20:28-20:34. Clients make a new identity at every start, so restarts are not affected; only an address change while running (phone Wi-Fi to mobile data, NAT rebinding).
  - Our bug: when the close is handled before the LIM delivery callback, `GotOutboundLIM`'s callback set the closed session back to Ready and reported it established. The dead link counted as connected and as a first hop for 25-30 s, path builds through it failed and the build backoff grew. Path persistence re-dialled the same relays all the time. New relays dialled at 21:21:30-21:21:50 were accepted, but the first confirmed publish came only at 21:23:25.
  - Fix (client side; relays can't be changed): the callback leaves a closed session closed; a CLOS within 10 s of dialling marks the relay as rejecting us, and `OutboundSessionMaker` doesn't dial it (any caller, incl. random dialling) for 5 min. Relays don't use this.
  - New test `tools/g44-rebind.sh PROBE SNAPP [ROUNDS] [LIMIT]`: moves the SNApp container to a new IP without an outage (old IP removed, so replies to the old NAT mapping are lost and the host NAT gives a new public port), then times the first confirmed publish and first OK GET of a fresh client.
  - A/B with `g44-rebind.sh` (first OK GET after the move): old daemon on the 7 h SNApp 46, 260, 192, 183, 185, 190 s (`g44-rebind-old-1126-0655`, `-0701b`); old daemon freshly started 34, 273, 37, 190, 170, 182 s (`g44-rebind-oldfresh-1126-0725`); first G44 version 72, 46, 37, 44, 37, 37 s (`g44-rebind-new-1126-0717`), every rejection became a cooldown. The deploy script removes the container, so the SNApp log of the first 6 old rounds was lost; later logs saved (`g44-snapp-*.log`).
  - Second form found in the old-daemon control (round 4, 1 rejection, 190 s): back on an address a relay already knows, the relay hands our handshake to its stale link for that address, which can't decrypt it; nothing comes back and the dial times out every 5 s for minutes. Same 5 min stale link, also what a blip over 25 s with an unchanged address (the 00:20 case) produces. Fix widened: an established outbound link that times out also puts that relay on the 5 min cooldown (`ILinkLayer::Pump`, called outside the session locks). Normal running doesn't trip it: all 81 link timeouts in the control log fell inside test rounds.
  - G44b (widened fix, daemon 178b172c7e19): 8 rounds with `PAUSE=150` so moves are at least as far apart as in the slow old rounds.
  - **G44b result (`g44-rebind-g44b-1126-0745`, 8 rounds, PAUSE=150): 8/8, first OK GET 37-42 s (median 39.5), publish 28-30 s.** Old daemon, 12 rounds: median ~186 s, 8/12 over 170 s. SNApp log (`g44-snapp-g44b.log`): 50 timeout cooldowns, 12 rejection cooldowns, 0 errors.
  - **G44 regression chain PASS (`light-1126-0823-g44`, `g44-asan-1126-*`, `g44-asan-wake-1126-*`).** Daemon wake 30/30; e2e 7/7 (ready 1.8-3.8 s; host 1 MB GET took 100 s against 42-46 s before, the phone's took 41 s, so probably the network); outage PASS; phone 7/7 (ready 4 s); ASan freeze 6/6, 0 reports, 11-13 s; ASan wake 4/4, 0 reports, 9-20 s.
  - Not tested: a real network switch on the phone (Wi-Fi to mobile data), which is the main real case for the client; the test moves only the SNApp. Not tested on armeabi-v7a/x86_64 devices.
- Deliverables (replace the 23:14/23:08 set): helpers 08:18-08:19 (arm64-v8a d2ceb63a80b1, armeabi-v7a 3a14d2f963f0, x86_64 1f5f3fbf3044), daemon 07:47 (178b172c7e19, running on the SNApp), the app patch 08:49 (identical to the tested build's patch).
- **G45 (S2, upstream, server side): after every publish fails, the SNApp waits the full 2.5 min republish interval.** Seen 2026-11-26 06:25 when tethering was switched off (laptop to Wi-Fi): new links 06:25:35, 11 paths built 06:25:37-40, but the publishes sent when the old paths died went over paths that were dead too; all 40 timed out at 06:25:42, and `ShouldPublishDescriptors` (`service/endpoint.cpp:802`) only allows the next one at last attempt + `IntrosetPublishInterval` (150 s; the 1 s retry applies only to time-stale intros). First confirmed publish 06:27:56. Probably also part of the steady ~170 s in the old G44 rounds. Fix idea: retry when the last attempt is unconfirmed after `PublishIntrosetTimeout` (20 s). Not fixed yet.
- **Mobile data test (2026-11-26):** user switched off USB tethering (laptop on Wi-Fi); phone Wi-Fi off, phone on LTE (rmnet0).
  - On-phone e2e over LTE (`mobile-e2e-1126`): 20/21. Runs 1-2 7/7; run 3 get-reuse 3/5: the SNApp's intro via wbwsa... was gone at the relay ("message N dropped by endpoint") but the SNApp still thought the path alive and kept it in the introset; the client retried it ~70 s before switching. Server side; worse with G45. Ready 3-4 s, 1 MB GET 33-40 s, echo 46-93 s.
  - UDP on the phone over LTE (`mobile-udp-1126`, probe needs liblokinet.so beside it): 199/200, 100/100, 200/200; RTT median 842 / 1218 / 1207 ms (Wi-Fi earlier 601 / 807). Carrier doesn't block UDP. Phone ping to 1.1.1.1 over LTE 28 ms.
  - New `tools/phone-switch.sh`: helper on the phone, GET through one tunnel every 3 s, logs the phone's route and the time to the first OK GET after each change. First run (`phone-switch-1126`) had no switch (Wi-Fi was not turned on in its 30 min): 368/368 GETs OK on LTE, median 1.5 s, max 7.1 s, so a 30 min soak on mobile data with no failure.
  - **Phone network-switch test (`phone-switch-1126b`), G44 helper: 4/4 switches recovered.** First OK GET after the new route came up: mobile to Wi-Fi 44 s and 48 s; Wi-Fi to mobile 11 s and 16 s (each switch also had 9-32 s with no route). Going to Wi-Fi, the phone's old links waited out the 25 s link timeout before new relays were dialled (10:42:24 last OK, 10:42:49 timeouts); why the move to mobile data was faster was not checked.
  - **Same run, before the switches: a 16 min outage on the SNApp side (10:23:21-10:39:39, 58 GETs failed).** The phone was fine (it found the introset 49 times and sent intros; never answered). The SNApp lost every relay link at 07:23 UTC and could not link any relay until 07:39:47 (3 at once, including the old ones): 1311 dial timeouts, ~500 "intro ack decrypt failed", only 17 relays tried. The G44 cooldown held 5 min (07:23:46-07:28:51) and the re-dials then failed too. **The independent dev daemon on the same laptop (`app-dev-lokinet`, other identity, mostly other relays) shows the same "intro ack decrypt failed" from 07:23 to 07:40 and none before**, so the trigger was on the laptop / Docker NAT / uplink side, not in our code or one relay. Laptop Wi-Fi had re-associated at 10:18:42 (kernel log; explains the 10:17-10:19 blips); nothing logged at 10:23. Undecryptable packets don't refresh a link in our code, so the "re-dials keep the relay's stale link alive" idea is not supported. Not explained: why replies came back undecryptable and why it lasted 16 min. Needs root next time (conntrack -L, tcpdump on docker0/wlo1). Two questions for the real server: does it happen without Docker NAT, and should a client try more than 17 relays in 17 min when nothing links (dialling is capped by max connections while dials are pending).
  - Mobile data summary: works (e2e 20/21, UDP not blocked, 30 min LTE soak 368/368, switches 11-48 s). Open: G45 fix. (The 16 min SNApp outage was the laptop's throttled Wi-Fi, see below.)
  - **16 min outage explained (user, 2026-11-26):** the laptop's Wi-Fi network throttles it when USB tethering is off; at such times it can't even ping google.com. So it was the uplink, as the second daemon suggested, not Lokinet. Remaining Lokinet question (minor): only 17 relays tried in 17 min while nothing linked. Long tests from the laptop should use the USB tether.
- **G46 (S1 for the app, upstream): idle open QUIC stream storm** (`ISSUE-idle-stream-storm.md`, found in the app's session 2026-11-25). Confirmed in code: `Connection::flush_streams()` (`llarp/quic/connection.cpp`) writes every open stream on every flush, even with no data and no FIN; ngtcp2 sends that as a zero-length STREAM frame (`ngtcp2_conn.c:3263`, "0 length STREAM frame is allowed") marked ACK-eliciting; every received packet flushes, so two ends with an idle stream answer each other's empty frame without end. The user reports their Wi-Fi throttles the laptop only while Lokinet runs; the storm (~1000 packets/s through every hop) is a likely trigger, not shown for the 10:23 outage.
  - Fix: skip a stream that has nothing unsent, is not new and is not waiting to send a FIN; ACKs and control frames still go out through the stream-less write.
  - Laptop rebooted at 11:38 (user); the scratchpad was cleared, nothing needed lost. SNApp restarted on the G44b daemon (178b172c7e19).
  - Reproduced with the issue's script (port 18080, `g46-storm-before.txt`), silent idle stream, SNApp rx kB/s per 5 s: old helper + old daemon 3 81 215 383 498 403 (helper CPU 6.1 s in 30 s); **fixed helper + old daemon 0 1 1 1 0 0 (0.3 s)**: fixing one end is enough.
  - Daemon with G46 built (f9b53eb8e9cd, 0 warnings, patch kept in the scratchpad until tested) and deployed (`g46-storm-after.txt`): old helper + fixed daemon 1 6 3 3 3 4 kB/s (0.7 s CPU); **fixed both, silent 60 s: 0-5 kB/s (0.7 s)**; fixed both, 12 GETs then idle: 1-5 kB/s (0.6 s).
  - Regression chain (Android + ASan builds, light-test without phone, ASan freeze) started. The daemon wake test and ASan live wake scripts were lost with the scratchpad (not relevant to this change). Phone not on adb after the reboot.
  - **G46 regression PASS (`light-1126-1152-g46`, `g46-asan-1126-*`, `phone-e2e-1126-g46`).** e2e 7/7 (1 MB GET 27.6 s, echo 31-33 s: faster than the 42-48 s of earlier runs, one run only); outage PASS (request 1 after the reconnect failed, request 2 OK: the test sent it 0-6 s before the SNApp's first publish, first time in 7 runs, a timing race, not this change); ASan freeze 6/6, 0 reports, 12-36 s; phone 7/7 on Wi-Fi (1 MB GET 25.9 s, echo 27.9 s). Not run: daemon wake test and ASan live wake (scripts lost with the scratchpad; this change doesn't touch clock code).
  - On the phone (`phone-idle-g46.txt`, helper on the A35, one silent connection for 60 s): SNApp rx 1-4 kB/s; helper CPU 4.4 s total since start.
- Deliverables (replace the 08:18/08:49 set): helpers 11:51 (arm64-v8a 1aaecef01c04, armeabi-v7a 7d2eb3eb1dd2, x86_64 57ebdfe92397), daemon f9b53eb8e9cd (running on the SNApp), the app patch 12:09 (identical to the tested build's; has G44 and G46). Still open: G45, issue B (concurrent `tcp` not idempotent).
- **G45 fix (2026-11-26):** `Endpoint::ShouldPublishDescriptors` now also returns true when the last attempt is unconfirmed after `PublishIntrosetTimeout` (20 s), at most once per `IntrosetPublishRetryCooldown` (1 s) since the last regen attempt. Baseline from saved logs, gap from the first new path after a burst of path deaths to the first confirmed publish: G44b run 151, 0, 0, 151, 0, 150, 0, 1, 0, 0, 0 s; fresh old daemon 0, 2, 124, 100, 33 s. Test: same 8 rounds as G44b (`g44-rebind.sh`, PAUSE=150) on the G45 daemon, then the same gap metric.
  - G45 daemon 8ddc79614b30 (0 warnings). `g44-rebind-g45-1126-1236`: 8/8, GET 39-45 s (publish 28-31 s), same as G44b. My "new path to confirmed publish" gap measure was wrong: the remaining 149-152 s gaps (also the 150-151 s ones in the G44b log) follow a publish that had already been confirmed just before (09:42:31, seen in the log), so nothing was waiting; the rebind rounds don't produce G45 at all (a late path death republishes over the new paths).
  - New `tools/g45-outage.sh [ROUNDS] [OUTAGE] [LIMIT]`: cuts the SNApp off for 60 s (all paths die, every republish fails, the old 150 s interval hasn't run out at reconnect) and times the first confirmed publish after the reconnect. A/B started: G45 daemon x4, then the previous (G46) daemon x4, then G45 back.
  - **First outage A/B was not a fair test of G45** (`g45-outage-new-1126-1304`: 9, 33, 10, 9 s; `g45-outage-old-1126-1313`: 250, 247, 248, 247 s). In the old-daemon rounds the SNApp had **no relay link** for ~4 min after the reconnect, and once its paths came back (10:18:26) it published within 1 s, so G45 was not what slowed it. Cause of the link stall (part of G44, missed before): on the disconnect the route poker saw the gateway go and called `Router::Freeze()`, which closes every link at once. Our CLOS can't reach the relays then, so they keep their end; but a link closed by us is not "timed out", so no cooldown was set, and the daemon re-dialled the same 4 relays every 5 s; after the reconnect, from the same address, those relays dropped the handshakes until their stale links expired (~5 min). Why the G45-daemon rounds dialled fresh relays instead and linked in ~3 s was not settled.
  - Fix (G44, widened again): `Router::Freeze()` puts every established outbound relay it closes on the 5 min cooldown (after the peer loop, outside the link locks).
  - Fair A/B started: daemon A = final code, daemon B = the same without the G45 hunk (restored afterwards); both have the Freeze cooldown; `g45-outage.sh` 4 x 60 s each.
  - **Fair G45 A/B (both with the Freeze cooldown), `g45-outage.sh` 4 x 60 s:** A = final (f3471a427276): confirmed publish 24, 12, 27, 8 s after reconnect, first new path to publish 1-3 s (`g45-outage-A-1126-1351`); B = without the G45 hunk (af9d01f8eae6): 103, 56, 119, 99 s, path to publish 34-112 s (`g45-outage-B-1126-1400`). Freeze cooldowns fired 18 / 21 times. G45 verified. A is back on the SNApp; endpoint.cpp has the G45 hunk again.
  - Final regression chain (Android, host release, ASan builds; light-test with phone; ASan freeze) started.
  - Final regression chain (`light-1126-1417-g45`, `g45-asan-1126-*`): builds 0 warnings; e2e 7/7; phone 7/7 (1 MB GET 21.8 s, echo 31.4 s); ASan freeze 6/6, 0 reports, 11-32 s; outage PASS but request 1 failed again (2nd run in a row). Cause: the test sent it at the first relay link (11:24:08), 7 s before the SNApp's republish (11:24:15); the client got the pre-outage introset with dead intros and the request ran out of time (its stream reached the SNApp at 11:24:32). Since G44 the first link returns seconds after the reconnect, so "first link" no longer means "nearly ready". `tools/g26-recovery.sh` now waits for a confirmed publish before request 1 (rerun `g26-recovery-1126-g45`: publish at 11:35:39, request 1 OK). Phone idle with the 14:14 helper: 0-4 kB/s.
  - **Mistake found:** `light-test.sh` redeploys the SNApp from the default daemon (`lokinet-daemon-build`), which still held B (the no-G45 comparison build), so that regression ran with G45 in the helpers but not on the server. Rebuilding the final daemon and rerunning the light regression with the phone.
  - **Final regression on the right daemon: PASS (`light-1126-1442-final`, SNApp on f3471a427276 = A, G45 in).** e2e 7/7 (ready 1.5-3.0 s, 1 MB GET 41.6 s, echo 36.5 s); outage PASS with request 1 OK (confirmed publish first, 11:48:45 UTC); phone 7/7 (ready 3 s, 1 MB GET 27.7 s, echo 29.3 s). ASan freeze 6/6 and phone idle 0-4 kB/s are from the 14:14 helpers (same client code). Not run: daemon wake test, ASan live wake (scripts lost in the reboot).
- Deliverables (replace the 11:51/12:09 set): helpers 14:14-14:15 (arm64-v8a 430560f29d9b, armeabi-v7a c716d8037583, x86_64 c8324ae3936f), daemon f3471a427276 (running on the SNApp), the app patch 14:37 (= tested build; G44 incl. the Freeze cooldown, G45, G46). Open: issue B (concurrent `tcp`), a storm-free run on the user's Wi-Fi without tethering, G40/G41, phone deep sleep, host soak, CPU/battery, WebSocket/TURN, 2/2 hops, Phase 7.
- **Issue B fixed (2026-11-26): `tcp`/`udp` not idempotent under concurrent requests.** Each request line runs on its own thread; `op_tcp` checked the cache, released the lock while `lokinet_outbound_stream` set up the tunnel, then inserted, so concurrent requests for one destination each opened a tunnel (the last overwrote the map). `op_udp` had the same check-then-insert race (stray sockets). Fix (helper only): `lock_destination(op, host, port)` holds a per-destination mutex for the whole request; different destinations still run in parallel. Contract §3: idempotent per (op, host, port).
  - New `tools/helper-concurrent.py HELPER SNAPP`: 3 x tcp :18080, 2 x tcp :18081, 3 x udp :7000 in one write; needs one port per destination and a GET through it. Old helper 0/3 (tcp 3 and 2 ports every run, udp 2 ports in 1 run); fixed 3/3 (`issueB-concurrent-1126.txt`).
  - Regression chain started: Android, ASan, TSan builds; the concurrency test under ASan and TSan; light-test with phone; ASan freeze. SNApp on f3471a427276 (default daemon is the final one now).
  - **Issue B regression PASS.** Builds 0 warnings (Android, ASan, TSan). Concurrency test under ASan 2/2, 0 reports; under TSan 2/2, 307 reports without the suppressions file, all with oxenmq in the stack (the documented zmq inproc hand-off noise; Phase 2's 0 was measured with `contrib/sanitizer-suppressions.txt`), **0 reports with it** (`issueB-tsan-supp-*`). Light regression (`light-1126-1506-issueB`): e2e 7/7, outage PASS (request 1 OK after the publish at 12:12:22 UTC), phone 7/7. ASan freeze 6/6, 0 reports. Daemon unchanged (helper-only fix), f3471a427276 on the SNApp.
- Deliverables (replace the 14:14/14:37 set): helpers 14:59 (arm64-v8a 6eea7adfd072, armeabi-v7a f0deeea5350a, x86_64 fa98f8d5703d; G44 incl. Freeze, G45, G46, issue B), daemon f3471a427276 (on the SNApp), the app patch 15:20 (library/daemon only; `helper/` is not in the patch by design: the app installs the built helpers pinned in `the app's helper hash list`, and `make-source-bundle.sh` packs `helper/` for the GPL bundle). `helpers.sha256` still pins the 2026-11-25 14:56 helpers; updating it is the user's call (the file says to do it on purpose after tests).
- Plan: the open items (storm-free Wi-Fi run, G40, G41, phone deep sleep, host soak, CPU/battery, WebSocket, TURN, 2/2 hops, Phase 7, plus the idle/CPU measurements) are now in `07-phase6-server-and-end-to-end.md` §6.9 as R1-R11, and Phase 7 lists them as a prerequisite (user request, 2026-11-26).
- **R1 host (2026-11-26, `r1-measure-host-1126.txt`, new `tools/measure-idle-cpu.py`):** release helper (14:59 build) in its own container (own netns counters), warm nodedb, one tcp tunnel with one idle open connection, one udp relay. **Idle: 11.5 MB/h down, 9.6 MB/h up** (~110 kB/min each way, plus ~0.4-0.55 MB bursts every 5 min), helper CPU 0.72 % of a core. **1 Mbit/s UDP** (1200 B every 10 ms through the relay to the SNApp echo, 63 s): 97.9 % echoed; interface 2.75 Mbit/s in / 2.29 out (~2.4-2.9x the payload); helper CPU 17 % of a core. ~21 MB/h idle (~500 MB/day) is a concern for phones: new finding G47 (not yet studied).
- R4/R5 prepared (not yet run): `tools/echo-server.py --ws` (stdlib RFC 6455 echo, checked locally), test SNApp gets the WebSocket echo on 18082 (`quic-listen=18082`) and coturn on 3478 (test/test, relays on loopback, peer = the UDP echo); `tools/ws-check.py`, `tools/turn-check.py`, client image `tools/client-image` (helper + turnutils_uclient).
- R6 (G40) fix written: `m_LastTX` is now steady_clock ms (atomic: written by the crypto worker in `Send_LL`, read on the loop in `ShouldPing`).
- **R6 (G40) test, idle A/B, 4 x 10 min (`g40-idle-*`):** old 11.0 / 10.6 MB/h down, new 10.6 / 11.3 MB/h: no difference; 0 link timeouts in all four. A debug run (`g40-keepalive-debug.log`, new `LogDebug("keepalive to")` in `SendKeepAlive`) logged **0 keepalives**: every link sent something at least every 2.3-4.3 s, so the keepalive was never due. The traffic keeping the links busy is DHT exploration.
- **G47 located (main part):** upstream `Router::Tick` explores every 2 s on a client through every connected relay, for ever (`router.cpp`, `interval = isSvcNode ? 5 : 2`); the idle client ran a steady 2 explores/s (20 per 10 s, 4 routers each) with ~1180 routers already known. Fix: a client with >= 250 known routers explores every 60 s (cold/small nodedb still every 2 s); known RCs are refreshed separately by `RCLookupHandler::PeriodicUpdate`. Built (0 warnings); measuring idle traffic and keepalives (`g47-idle-1126`).
  - **G47 + G40 measured (`g47-idle-1126`, debug log): idle 6.5 MB/h down, 6.9 MB/h up** (was 10.6-11.3 / 8.8-9.9), helper CPU 0.57 % (debug logging on); 72 explores in ~11 min (was ~2/s); UDP stream 99.8 % echoed, 23 % CPU (debug on). Keepalives now fire on quiet links (link-layer `keepalive to` every 5 s), 0 link timeouts.
  - But the session keepalive came in bursts of 8-12 at the same instant every 5 s (707 to one relay in 11 min; gaps 0.0 s x623, 5.0 s x33): `m_LastTX` only moves when a crypto worker sends, and each `Pump` until then queued another ping. Fix: `SendKeepAlive` stamps `m_LastTX` when it queues the ping. Rebuilt, re-measuring (`g47b-idle-1126`).
  - **Duplicate pings fixed (`g47b-idle-1126`):** session keepalives min gap 5.00 s on every link (198 in 10 min, was 1867); idle 7.2 MB/h down / 6.0 up (same as before within noise); 68 explores; 0 link timeouts. The 30 s UDP stream echoed 84.1 % this run (97.9 / 99.8 % before): single run, watch in the regression. Remaining idle: ~35-90 kB/min plus ~0.3-0.4 MB every 5 min (R12 continues).
  - Chain started: daemon + Android + host builds, light-test with phone (redeploys the SNApp with the WebSocket echo and coturn), ASan freeze, R4 `ws-check.py` (1000 + 1000 messages, 300 s idle), R5 `turn-check.py` in the client image.
  - Chain8 (`light-1126-1711-g47`): builds 0 warnings, daemon 416f7232ae4f (SNApp now runs it, with coturn and the WebSocket echo). **light-test stopped by its watchdog at 17:12:20** (RTT 58 -> 300-520 ms, then 60 % loss): it started while `run-test-server.sh` rebuilt the image, which this time apt-downloaded coturn; network fine again a minute later (0 % loss, 58 ms). Most likely the download on this Wi-Fi, not Lokinet; rerun. ASan freeze 6/6, 0 reports.
  - **R4 first try void:** ws-check sent one message at a time, 840 ms per round trip (1000 took 840 s), so the 1200 s timeout would hit before burst 2; stopped it; ws-check now keeps 50 in flight.
  - **R5 TURN: PASS** (`r5-turn-*`, `uclient-0.txt`): allocation through the helper's UDP relay, coturn relayed to the SNApp's UDP echo, 18/20 messages back (10 % loss), RTT 658-672 ms. (Parser printed "sent=0": it read the first progress line; fixed to use the final total.)
  - Re-running light-test (with phone) and R4.
  - **Re-run (`light-1126-1735-g47`): light regression PASS** on daemon 416f7232ae4f: e2e 7/7, outage PASS (request 1 OK after the 14:42:13 UTC publish), phone 7/7. **R4 WebSocket PASS** (`r4-ws-*`): 1000 echoes in 16.8 s, 300 s idle, 1000 in 18.5 s, no disconnect.
  - Plan updated: R1 (host part), R4, R5, R6 marked done in §6.9; host checks 1-12 done; G40 fixed and G47 part fixed in `00-findings.md`; results in `e2e-results.md`.
- Deliverables (replace the 14:59/15:20 set): helpers 17:10 (arm64-v8a a47bd75ea7fd, armeabi-v7a 45ffae06da4f, x86_64 9869fef361ad; adds G40, G47), daemon 416f7232ae4f (on the SNApp, with coturn + WebSocket echo), the app patch 17:49.
- **R1 phone (Galaxy A35 on Wi-Fi, USB powered; `r1-measure-phone-1126.txt`):** helper idle 10 min with one silent connection: **3.2 % of a core** (host 0.6 %). 1 Mbit/s UDP (6000 x 1200 B every 10 ms, on-device probe): 5979-5980/6000 echoed, median 935-1072 ms; **probe CPU 98 % of a core** mid-stream (host helper 17-23 %). New finding G48 (one core nearly saturated at 1 Mbit/s on the phone), measured with the probe (same library as the helper). Traffic per hour on the phone not measurable per process; the host container figure stands (same code). Script hiccups along the way (pidof race, unset path) fixed in `phone-stream.sh` (scratchpad).
- R7 (G41) (a) fixed: `HandlePathLatencyMessage` drops a sample >= `path::alive_timeout` (it measured a suspend: the router clock counts through it since G36) and logs it. (b) (wall time read once at start) to be recorded as accepted: re-reading wall time mid-run brings back the backward jumps G36 removed; phones set their clock from the network before apps start. New `tools/clockshim/suspendshim.c`: LD_PRELOAD offset on CLOCK_BOOTTIME/REALTIME from a file, MONOTONIC untouched (like a real suspend).
- **R7 (G41) done:** simulated suspends (`g41-suspend-shim`, `tools/clockshim/suspendshim.so` in the helper's container, 10 x +120 s every 30 s): 1 latency sample of 2m00.476s dropped as intended, 10 time skips seen (G36 path), GET OK before, after jumps 3/6/9 and at the end. (b) recorded as accepted in `00-findings.md`.
- `tools/soak.py` now pings a WebSocket every 25 s (tunnel to the SNApp's echo on 18082, reconnect after a failure; columns ws_ok, ws_fail; totals in the summary).
- **R2/R3 started:** 2 h soak of the release helper (17:10 build + G41a) on the owner's Wi-Fi, tethering off, with a ping logger (laptop to 1.1.1.1 every minute) to catch a throttle.
- **R2 host release soak: PASS** (`soak-r2-1126-1816`, 120 min, release helper 17:10 build + G41a, owner's Wi-Fi, tethering off). RSS 22076 -> 22310 kB median (+1 %, limit 25 %; soak 2 failed at +27 %), fds 61 -> 62, helper alive; recovery +1 min after the SNApp restart and after network_changed. GETs 106/120, WebSocket pings 245 ok / 18 failed, UDP 39.7 % loss: all of it in one spell, below.
- **R3: the owner's Wi-Fi throttle reproduced and measured.** UDP stream (min 10-30, 160 B every 20 ms, ~64 kbit/s payload, ~0.2 Mbit/s on the wire): laptop ping to 1.1.1.1 went 58 ms -> 188 -> 274 -> 2144 ms, then **70-89 s average RTT with 40-50 % loss** (18:35-18:51); from soak minute 23 every GET, WebSocket ping and UDP packet failed; it cleared ~5 min after the stream stopped (min 35). Minutes 35-120 (TCP + WebSocket only) stayed clean (~58 ms). Our rate can't fill a Wi-Fi link and minute-long RTTs are not our own queue: a policer/shaper on that network, triggered by a sustained Lokinet UDP flow (a call) within ~13 min. G46 (storm) was not the only trigger. New finding G49 (deployment risk).
- **New finding G50 (upstream, QUIC timer spin), from the R12/G48 lead:** `Connection::schedule_retransmit` turned a sub-ms wait into 0 ms (`duration_cast` truncates), so the timer fired before the expiry, ngtcp2 had nothing to do, and it was set to 0 ms again: ~50 loop spins per expiry, seen idle in bursts ~4 times a second (746 fires in 3 min; 712 of 782 schedules were < 1 ms ahead; DIAG48 counters, since removed). Fix: `std::chrono::ceil`. QUIC carries only the TCP tunnels, so this costs CPU on idle and busy TCP connections (WebSocket, downloads), not on UDP flows: it does not explain G48 (UDP). A/B (idle 180 s CPU + 3 x 1 MB GET CPU, old vs new, 2 rounds) running.
  - G50 A/B (`g48-quic-timer-ab.txt`, host, 2 rounds each): idle 180 s CPU 0.38/0.51 % old vs 0.40/0.38 % new; 3 x 1 MB GET CPU 5/7 % vs 6/4 %; all 12 GETs OK. No measurable difference on the host (each spin costs microseconds here); kept as a correctness fix, to be measured on the phone (R9).
- **R12 status:** exploration (the main part) fixed. The client's own introset publishing (~1 per minute plus one per path death; roughly 10 % of what remains) can't be turned off today: `[network] reachable` only applies to the TUN endpoint (`handlers/tun.cpp:281`), the library's null endpoint always publishes (`m_PublishIntroSet = true`). Doing it needs a library option and a test that server pushes still reach an idle client after its paths rotate (server must learn new intros from the client's QUIC keepalives instead of the DHT). Remaining idle traffic otherwise path maintenance (builds, latency probes, link keepalives). Next step recorded, not done.
- Chain10 (G41a + G50; daemon 75066457ae2e, builds 0 warnings): light regression without phone PASS (`light-1126-2053-g50`: e2e 7/7, outage PASS, request 1 OK). ASan freeze 6/6, 0 reports; WebSocket 1000 + 1000 echoes, 300 s idle, no disconnect; concurrency one port per destination. **Regression PASS** (phone part pending).
- Phone: the user plugged it in, but adb saw no device (USB debugging authorisation or the cable mode probably needs a look). Not done yet: phone e2e on the new helpers, `tools/phone-sleep.sh` dry run, R8/R9 unplugged session, G48 profile. Waiting on the owner: R10 (hops), permission to characterise G49.
- **R8 phone deep sleep: PASS** (`r8r9-phone-sleep-1126.txt`, `tools/phone-sleep.sh`; A35 on Wi-Fi, helper 20:56 build detached from adb). Unplugged 22:11:25-22:53:23 (batterystats), screen off 22:11:33 except 6 s at 22:36. The phone suspended (log uptime ~22 min behind wall time; G36 timeskip of 1m02s detected at 22:37, network state reset). After plugging back in: helper alive (same pid), first OK GET through the same tunnel in 10 s. Helper CPU over the 49 min: 58 s (~2 % of a core average).
- **R9 idle part:** 86 % -> 86 % over 42 min unplugged (< 1 % of 5000 mAh), with the helper connected (the app was also in the foreground at the start). Per-uid estimate not produced (batterystats computed drain 0). **The call part did not run:** it was scheduled with `sleep 2100`, and Android's `sleep` does not count suspended time; fixed (wait by wall clock), call part to redo. Script fixes on the way: mkfifo is refused in /data/local/tmp (now `tail -f` of a plain file), pkill patterns that matched their own shell, noisy battery line.
- R9 call part, attempt 2 (`r9-call-plugged-1126.txt`): the phone stayed plugged in (batterystats: no unplug after 22:56; battery 87 -> 92 %), so no battery figure. The 5 min call-like stream ran on schedule (23:01:24-23:06:57, wall-clock wait works): 14630/15000 echoed (2.5 % loss), median 971 ms, p95 1067 ms. Helper alive, GET 2 s; helper CPU 96 s over 34 min awake (~4.7 %). Battery under a call still to measure (needs ~15 min unplugged).
- **G48 profiled** (simpleperf on the A35, probe in a 1 Mbit/s UDP echo stream, 25 s, 82,288 samples; `g48-simpleperf-*.txt`; the stream lost 28 % while profiling with call graphs): 79 % of cycles in liblokinet, 19 % libc. **Per-packet Ed25519 is the largest single cost: `ProtocolFrame::Verify` (every received frame) 15.4 %, `ProtocolFrame::EncryptAndSign` (every sent frame) 6.8 %** (top self symbols fe25519_mul 10.4 %, fe25519_invert, ge25519_*, SHA512). Link-layer IWP encrypt 4.3 % / decrypt 2.2 %, chacha20 4.4 %, blake2b 2.4 %, allocation (scudo) + memset/memmove ~8 %, logging formatting ~1-2 %. Upstream protocol: every hidden-service frame carries an Ed25519 signature by the sender's identity. Cutting it means a protocol change on both ends (we control app and SNApp): e.g. authenticate frames of an established session with a MAC keyed by the session key, keep signatures for session set-up. Security-relevant: owner's decision; not done.
- **2026-12-19 (three weeks later).** The test SNApp (daemon 75066457ae2e) had exited with 139 on 2026-11-27: the laptop slept 10 h (s2idle, 00:50-10:57 local), the daemon detected the 10h07m time skip and thawed, and 18 ms later its deadlock watchdog aborted ("mascott of the deadlocked router"). **New finding G51 (G37 incomplete).** On this laptop CLOCK_MONOTONIC does stop during s2idle (BOOTTIME - MONOTONIC = 28,244 s this boot), and the daemon's steady_clock is the system libstdc++ (CLOCK_MONOTONIC), so G37's `_lastTickAwake` should not have looked stale; cause not found. Mitigation: `Router::LooksAlive` no longer reports a deadlock on a stale tick at once; it posts a no-op to the loop (`call_soon`, thread-safe) and reports a deadlock only if that has not run 10 s later (a real hang still aborts, ~10 s later than before).
  - Test (`g51-watchdog-ab.txt`, `g51-*.log`): `tools/clockshim` now has `SUSPENDSHIM_MONO=1` (moves CLOCK_MONOTONIC too; checked: steady_clock +600 s). SNApp with the shim, 5 x +600 s: old daemon 5/5 survived, fixed daemon 5/5 survived (9 confirmed publishes after the jumps): the false alarm needs the watchdog's 1 s check to land between the jump and the next 250 ms tick, so it was not reproduced. Regression for the fix shown (normal operation through the jumps); the real-hang abort path not exercised. Daemon d3f4b961d06b (2 new warnings, both in vendored ngtcp2, -Wmaybe-uninitialized; gcc 15.2.0-16ubuntu1). SNApp back up on it.
- Git: the tree is now a repo pushed to https://github.com/MuyalaIanNapali/lokinet-android-service (public; user's request, renamed from lokinet-android-service); build outputs and test-run logs stay out.
- New test phone: Redmi Note 8 (Android 11, arm64, Snapdragon 665), test-only, may be changed freely (user).
- **Neutral naming (user, 2026-12-19):** repo renamed to `lokinet-android-service`; contents no longer name the app: comment tags `android (Gxx)`, version tag `android.1` (also reset in all 7 build dirs' CMake caches, where the old tag was cached), helper `0.9.16-android`, test container/image `lokinet-test-snapp` / `lokinet-test-client`, TURN realm `lokinet.test`, patch now `patches/0001-lokinet-android.patch` inside this repo (make-patches.sh default). History squashed to one neutral commit. Helpers rebuilt: 0 warnings, report `0.9.16-android.1` (arm64-v8a 2303f039f1fd, armeabi-v7a 87d4b3006715, x86_64 90c157110183).
- **Test artifact (my mistake):** the G51 shim containers used the real SNApp's data volume (same identity) with the clock jumped up to +3000 s, so they published introsets dated up to ~07:03 UTC (about an hour ahead). DHT nodes keep the newest-looking introset, so for about an hour clients got intros on dead paths: Redmi e2e 2/7 at 09:40 local (every request "message dropped by endpoint"), and the laptop probe failed too. Shim tests must use a separate SNApp identity.
- **Redmi Note 8 (2026-12-19):** phone e2e 7/7 (`phone-e2e-1219-redmi.txt`, after the introset artifact cleared; ready 3 s, 1 MB GET 28.6 s, echo 36.1 s). CPU (`redmi-cpu-1219.txt`): helper idle 5.1 % of a core; probe at call rate (160 B / 20 ms) **91 %**, at 1 Mbit/s 148 %.
- **G48 part 2 found and fixed (inline work).** simpleperf at call rate on the Redmi (`perf-call`): 40 % of cycles in the kernel; inclusive oxenmq worker threads 33 %, proxy loop 22 %, zmq_msg_send 12 %, write() 11 %, zmq command processing 10 %, zmq_poll 9 %, while Ed25519 verify was 8.6 %. Every small per-packet crypto job went through `Router::QueueWork` -> oxenmq worker (zmq inproc message, eventfd writes, polls, thread switches). Fix: new `RouterConfig::m_inlineWork`; the embedded library sets it (clients only; `LOKINET_INLINE_WORK=0` restores the pool), and `QueueWork` then posts the job to the loop with `call_soon`. Daemons keep the worker pool. A/B on the Redmi, same build (`redmi-g48b-ab2.txt`): call rate **47 / 47 % inline vs 107 / 82 % pool** (loss 3-4.5 % both); 1 Mbit/s **64 % vs 139 %**. (The first A/B, `redmi-g48b-ab.txt`, is void: the laptop's network degraded during it, 30 % loss / 0.66-2.4 s RTT, after ~8 min of UDP streams on this new network: second G49 data point. It also degraded briefly near the end of the second A/B.)
- Regression chain for inline work started (daemon + ASan builds, light-test with the Redmi, ASan freeze, WebSocket, concurrency).
  - **Inline-work regression PASS** (`light-1219-1116-g48b`, daemon d1b91fd4ae9c, builds 0 warnings): e2e 7/7, outage PASS (request 1 OK after the 08:22:49 UTC publish), Redmi phone 7/7 (1 MB GET 52 s, echo 74 s on this Wi-Fi); ASan freeze 6/6, 0 reports; WebSocket 1000 + 1000 echoes, 300 s idle, no disconnect; concurrency one port per destination. Host ready times in light-test were 7-8.8 s (freshly restarted SNApp); a separate A/B (`g48b-ready-ab.txt`, 4 each, same build) shows no startup cost: inline 2.0-2.3 s, pool 1.5-3.3 s, all GETs OK.
- **R9 on the Redmi, simulated unplug** (`r9-redmi-sim.txt`, `dumpsys battery unplug` + batterystats reset, screen off; helper detached via `tools/phone-sleep.sh`, idle 15 min then a call-like stream for 10 min, 160 B / 20 ms, on the device): batterystats estimate for the shell uid (helper + stream) **9.86 mAh in ~27 min** (cpu 5.70, wifi 4.16) of a 4000 mAh battery (about 0.25 %, ~22 mAh/h for this mix); phone total 27.5 mAh. Helper CPU 74 s over 28 min; helper alive, GET 2 s after. These are power-profile estimates, not measured drain. The stream itself lost **37.4 %** (median 1038 ms), far worse than the 3-5 % of short runs; the laptop's network was not logged during it, so network shaping (G49) vs the phone throttling a screen-off process is not settled.
- **R9 loss diagnosis** (`r9-loss-diag.txt`, Redmi, call rate 5 min): screen on **42 % loss**, p95 15.5 s, while the laptop's own ping stayed clean (0/39 rounds degraded); the screen-off run produced no result. So not the screen state. Short Redmi streams lose 3-5 %, long ones ~40 %, with the laptop on the same Wi-Fi unaffected: fits shaping of the sending device (G49, per device), not yet shown; to test with pings from the phone itself during a long stream. A daemon build was loading the laptop (and so the SNApp container) during this run, which may also have contributed.
- **G48 MAC implemented (testing pending):** messages advertise `FrameMacCapable` (bit 8 of `ProtocolMessage::version`, ignored by older peers); a side uses a session-key MAC instead of the Ed25519 signature on a session only after the peer showed the bit on it; MAC = keyed BLAKE2b (32 bytes) with a key derived from the session key and its own label, in Z's first half, Z's second half zero; receivers check the MAC first, else verify the signature. Key-exchange frames stay signed. `LOKINET_FRAME_MAC=0` disables advertising and sending. Host build clean.
- **R10 decided (owner, 2026-12-19): 2 client + 2 server hops.** The helper now takes `--hops N` and defaults to 2; `contrib/server/run-test-server.sh` defaults to 2. Test tools that pass hops explicitly keep their values.
  - **G48 MAC compatibility** (`g48-mac-compat.txt`, ws-check 200 + 200 echoes through the helper): new client vs pre-MAC SNApp: PASS, no MAC switch on either side; new client vs MAC SNApp (752fbf43d6b7): PASS, both switched to MACs (frames then carried MACs both ways; a fallback would have failed as a bad signature); client with `LOKINET_FRAME_MAC=0` (stands in for an old client) vs MAC SNApp: PASS, the SNApp did not switch. 0 "Signature failure" in any log. Fixed: a disabled client no longer records the peer's capability.
  - **G48 MAC CPU** (Redmi, same build, `redmi-g48mac-ab.txt`, SNApp with MAC, probe 4 hops): call rate MAC on 36 / 34 % vs off 38 / 44 % of a core (~15 % less); 1 Mbit/s 63 % (5.5 % loss) vs 52 % (25 % loss: fewer packets processed, so not comparable; per received packet about equal). Modest gain, smaller than the ~22 % Ed25519 share seen on the A35 at 1 Mbit/s.
  - Regression chain for MAC + R10 hops started (daemon + ASan rebuild, light-test with the Redmi, ASan freeze, WebSocket, concurrency).
  - **Regression PASS for MAC + R10 hops** (`light-1219-1337-g48mac`, daemon d71628d240c4, builds 0 warnings): e2e 7/7, outage PASS, Redmi 7/7 with the helper now at 2 client hops (repeat GETs ~1.1 s, 1 MB GET 16.5 s, echo 17.8 s; at 4 hops on the Redmi earlier today 1.6-2.4 s, 28-52 s, 36-74 s); ASan freeze 6/6, 0 reports; WebSocket 1000 + 1000 echoes, 300 s idle, no disconnect; concurrency one port per destination.
- **R10 measured at 2/2** (see go-no-go.md): laptop median 505-573 ms, Redmi 494-766 ms; the 300 ms target is still not met on this network.
- **G49 threshold experiments (owner approved, 2026-12-19; `tools/g49-trigger.sh`, `g49-*-1400/1422/1444.txt`):** on the current network nothing was throttled: laptop at call rate 20 min, laptop at 1 Mbit/s 20 min, Redmi at call rate 20 min (pinging from the phone itself as well): every device ping round clean (~19-33 ms, 0 % loss). So the strong throttle of 2026-11-26 (laptop ping 70-89 s) was a property of that network; on this one it does not occur. G49 stays recorded as a deployment risk for some networks.
- **New finding G52: sustained Lokinet UDP streams lose most packets after the first ~5 min while the network is fine.** Per 5 min probe chunk (each a fresh client): laptop call rate 1.8 % -> 67.7 % -> 63.6 %; Redmi call rate 3.4 % -> 12.1 % -> 61.8 %; laptop 1 Mbit/s 2.2 % -> 16 % -> 3.4 %. Explains the R9 losses (37 %, 42 %). The SNApp rebuilds all its paths every 5 min (11:01:57, 11:06:59, 11:11:59 UTC); the bad chunks line up with those rotations. Hypothesis: clients keep sending to a SNApp intro whose path has expired/been replaced and do not shift to a fresh intro in time. New `tools/udp-stream-trace.py` (loss per 30 s through the helper, log kept) running.
- **G52 traced** (`g52-trace-1.txt`, `tools/udp-stream-trace.py`, laptop helper, 12 min call rate): loss was a steady ~64 % from the first second for 11 min (about 18 of 50 packets/s got through), then 0.3 % within a minute. Every client outbound path in that time ended at the same SNApp intro relay (`mg1pr3765w…`); loss stayed while the client rebuilt those paths at 15:10, and ended when the client moved to a different SNApp intro (`3m9n89nnha…`) at 15:16:59. So one SNApp intro path/relay passed only about a third of the data while still passing its latency tests, and the client stayed on it until the intro rotated. Relays in this code have no per-path data limit; the relay is probably overloaded or misbehaving (not ours to fix). Client-side options, not yet chosen: spread a UDP flow over the SNApp's 2-3 best intros; rotate the remote intro every couple of minutes; use QUIC loss on TCP tunnels to trigger an intro shift.
- **R12 server push test** (`tools/push-check.py`, push mode in `echo-server.py`, SNApp at 2 hops): client publishing its introset (22 publishes) 30/30 pushes over 30 min, longest gap 61 s; client **not** publishing (0 publishes) also **30/30, longest gap 61 s**, across its path rotations. The first no-publish attempt never became ready: `ShouldPublishDescriptors` returned false at once, so the local introset was never built and `IsReady` (needs its intros) stayed false; fixed (the local introset is kept fresh on the usual schedule; RegenAndPublishIntroSet stops before signing). **The library now defaults to not publishing** (`LOKINET_PUBLISH_INTROSET=1` publishes). Idle-traffic A/B running.
- **G52 fix (owner chose "rotate relays", 2026-12-19):** `OutboundContext::ShiftIntroduction` now first takes the newest usable intro on a *different* relay (not expiring soon, not blacklisted) and falls back to the old same-relay preference only if there is none; `LOKINET_INTRO_ROTATE=0` restores the old order. Caps time on a relay that drops data while passing latency tests to one rotation (~5 min) instead of as long as the remote keeps building paths to it. Host build clean; full builds and regression next.
  - Idle-traffic A/B (`r12-idle-ab.txt`, same build, container, 10 min each): not publishing 4.8 / 5.4 and 5.4 / 5.7 MB/h (down / up), publishing 5.7 / 5.5 and 5.5 / 5.5 MB/h (12 and 7 publishes): a small saving, within run-to-run noise. Idle traffic per client is now ~5.5 MB/h each way (was 11.5 / 9.6 before G47).
  - Builds with G52 + R12: daemon 0dfcf5c60676, Android, ASan, 0 warnings. Regression chain started (light-test with the Redmi, ASan freeze, WebSocket, concurrency, push without publishing, 10 min UDP trace).
  - **Regression PASS for G52 + R12** (`light-1219-1708-g52`, daemon 0dfcf5c60676): e2e 7/7, outage PASS, Redmi 7/7 (2 hops: repeat GETs ~1.1 s, 1 MB 18.9 s, echo 24.6 s); ASan freeze 6/6, 0 reports; WebSocket 1000 + 1000, 300 s idle, no disconnect; concurrency PASS; push without publishing 5/5; **10 min call-rate UDP trace 0.7 % loss** with 2 intro relays used (`g52-trace-reg.txt`): the rotation costs no loss of its own. (A bad relay can't be reproduced on demand, so the fix's benefit is by construction: at most one rotation, ~5 min, on such a relay.)
- **Phase 7 (2026-12-19).**
  - Docs: tasks 4 and 5 done: `THIRD-PARTY-LICENSES.md` and a new `readme.md`. Task 6 done: memories updated for both projects.
  - Task 2: removed the CMake options and branches for Apple, Windows, daemon, tests, hive, GUI, installer, peerstats, bootstrap tool, systemd, coverage, cross-compile and docs, plus the external submodule check. Deleted 13 unused cmake modules, the doxygen/mkdocs files, `external/cpr`, the cppzmq demo and `llarp/apple`.
  - Tasks 1 and 3: the used-files check against every build's depfiles finds 11 tracked sources unused. All are kept: test tools, a public API header, and library headers in fmt, oxenc and ntrup. `external/` has no docs, tests or CI left; Phase 0 had already removed them.
  - **Task 7, final run from clean:**
    - Tree: 985 tracked files (llarp 375, external 421).
    - Builds: host release, ASan and 3 Android ABIs in 41 min. No warnings in our code (it builds with `-Werror`). The 3947 warnings are all in downloaded or vendored dependencies; 3536 of them are one `__ANDROID_API__` redefinition.
    - `check-elf` OK on every ABI.
    - Sizes: helper 10.68 / 9.68 / 11.14 MB (arm64 / armeabi-v7a / x86_64); liblokinet 14.14 / 12.37 / 14.58 MB.
    - Daemon rebuilt from upstream plus the patch: 0dfcf5c60676, identical to the deployed one.
    - e2e 7/7; Redmi 7/7.
    - **ASan pair test FAILED.** The serving probes are embedded clients, and since R12 they no longer publish their introset, so nobody could find them. The probe's serve modes now set `LOKINET_PUBLISH_INTROSET=1`.
    - One ASan heap-use-after-free in the UDP client after its `udp_establish` timed out. The stack was lost when the test killed the process. Rerunning with the fixed probe.
    - ASan pair test rerun with the fixed probe (`p7-pair-asan2`): **6 of 6 PASS, 0 ASan reports**. Both serving probes published their introsets.
    - The use-after-free didn't come back in 3 runs of the same timeout case (a UDP client to an unreachable address). 12 more runs are going, with ASan writing its report to a file.
    - Not run here: the app's instrumented tests. They belong to the app repo.
    - **The use-after-free was in the test probe, not the library.**
      - Cause: after `lokinet_context_start`, the probe's UDP bind and establish failure paths returned from `main` without `lokinet_context_free`. `exit()` then ran static destructors while Lokinet's threads were still running.
      - Reproduced 3 of 12 times under ASan (a UDP client to an unreachable address). The report always died before its stack could be printed, because the process exited mid-report. gdb changed the timing too much: 0 of 10 hits.
      - Fix: both paths now close the UDP socket and free the context first. After the fix, 0 of 12.
      - The helper was not affected: it frees the context and then calls `_Exit`.
- **Issue D (tunnel drops "peer silent" on phones), investigated 2026-12-20.** Cause found in the dev SNApp log: the SNApp declared its path `9c1a4064…` dead (failed liveness check) at 18:18:19 UTC and deleted it 15 s later; the relay kept it, and its intro stayed in clients' cached introsets. Clients that moved onto that intro had all packets dropped ("no path for downstream message", 37 drops in 18:20:20–49 and 18:24:38–25:14), and the QUIC idle timeout (30 s) fired before the client's intro give-up (sendTimeout 40 s). Both unexplained drops match to the second. `tools/tunnel-hold.py` (new; app-like WebSocket + requests) 30 min on Redmi and laptop: no drop (needs a SNApp path death first). Plan in `ISSUE-idle-stream-storm.md` §D: (1) SNApp keeps timed-out paths until expiry so late traffic reanimates them; (2) client shifts intro after 15 s of silence instead of 40 s; (3) clearer close-reason logs; deterministic repro via a test-only switch that drops a SNApp intro path locally.
- **Issue D fixed (G53, 2026-12-20):** daemon keeps timed-out paths until expiry (`LOKINET_KEEP_DEAD_PATHS`), client leaves a silent intro after 15 s with a QUIC-probe nudge (`LOKINET_SILENT_INTRO_SHIFT`), clearer close logs, test switch `LOKINET_TEST_ABANDON_PATH`. A/B with abandon every 120 s: neither 5/5 drops; keep only 0 (5 reanimations); shift only 0 in 10 (stalls 8–15 s); both 0. Regression on daemon 7a6f65deb6e8 / arm64 helper 3110a51d3a48 all PASS (builds 0 warnings, e2e 7/7, outage, Redmi 7/7, ASan freeze 6/6 0 reports, ws, concurrency, push, Redmi tunnel-hold 20 min 39/39 hb, 1 shift). Open: app on both phones 1–2 h against the dev SNApp after the owner redeploys.
- **Call latency (2026-12-20):** issue `ISSUE-call-latency.md` (call RTT ~1.03 s = the two legs' Lokinet RTTs). Plan in `docs/plan/call-latency-plan.md`: measure, then latency-aware intro/path choice (step 2), then fewer relays per call (direct phone-to-phone, or 1-hop SNApp) pending owner decisions.
- **Call latency, Lokinet side (2026-12-20):** step 1 route logging; step 2 latency-aware intro choice (G54: probe 3 best intros, move by whole RTT, 3 paths to the chosen intro; upstream's constant swap-to-next and wrong-intro fallback fixed) and SNApp fast-intro publishing (`LOKINET_FAST_INTROS`); option A direct calls: helper `udp_peer` op (lower address dials, answerer publishes via new `lokinet_set_reachable`), `features` in hello; G55 repeat-lookup hang fixed. A/B 6 rounds one leg: old 477–898 ms (avg ~650), new 464–541 (avg ~496); direct 325–455 ms. Tool `tools/call-latency.py`. App-side note written to the app repo (`lokinet-host/CALL-LATENCY.md`). Regression chain `chain-lat.sh` running.
- Call-latency regression (daemon 0f54bd9130ce; helpers arm64 49315eaedc02, armeabi-v7a f9a48900d7a2, x86_64 e8e3e62ab0b1): builds 0 warnings; light e2e 7/7 + outage PASS; direct ×2 (10.1 % loss, first 30 s + jitter; 1.7 %), direct ASan 0.1 %, 0 reports; via new SNApp 600/499 ms; ASan freeze 6/6 0 reports; ws, concurrency, push PASS; issue D shift-only 5 shifts 0 losses; Redmi 20 min 40/40 hb, 38/38 GET, route ~416 ms. Direct dial connects in 1.3–2.5 s (G55 fail-fast seen). Open: jitter bursts of 1–2 s with unchanged route.
- **G56 / app review F43 (2027-01-01): a direct call's media could be drawn off by another local app.** `peer_from_app` now keeps the first local source port as the relay's owner; another port takes over only after 15 s without a packet from it, and other senders' packets are dropped (not forwarded to the peer). New `tools/call-latency.py hijack` mode. Old helper: FAIL (intruder_rx 6, markers back 10); new: PASS (0, 0, loss during 0.1 %, takeover 15.5 s); ASan PASS, 0 reports (loss during 8.3 %, ASan's slowdown). Regression: direct 0.8 % loss, median 571 ms; builds 0 warnings in our code; light e2e 7/7 + outage PASS; Redmi e2e 7/7. Note: host udp-1200 (TURN `udp` path, unchanged code) lost 38 % in one run with a clean ping; earlier runs 0–8 %. Helpers: arm64-v8a 020d394cd242, armeabi-v7a 09d42b2111ad, x86_64 b7d1cb579680; daemon unchanged (0f54bd9130ce).
- **G57 (2027-01-01): `peer_ports` for direct relays.** Reported from the app's session: with only the 15 s rule, WebRTC's new socket after a network change was ignored while the old one still sent, and WebRTC gave the route up first. New optional request `{"op":"peer_ports","local_port":L,"ports":[...]}` (feature `peer_ports`): the app lists 1-16 own source ports, each request replaces the list, an empty list is refused; once set, only listed ports are accepted and the listed port that sent last gets the replies at once; without a list the 15 s rule stays. New `tools/call-latency.py ports` mode. Results: release PASS (unlisted_rx 0, markers back 0, first reply on the new socket 0.01 s, follow 100 %, loss 3.3/4.0 %); ASan PASS, 0 reports (follow 99.8 %); hijack without a list still PASS (takeover 15.4 s); builds 0 warnings in our code; light e2e 7/7 + outage PASS; Redmi e2e 7/7 (hello lists udp_peer, peer_ports). Helpers: arm64-v8a b447a8910fae, armeabi-v7a e200d31d7849, x86_64 740d192f8cdf; daemon unchanged (0f54bd9130ce).
- **G58 (2027-01-01): a paused local reader cut a `tcp` tunnel.** Reported from the app: a download whose reader stopped for ~24 s was cut and had to resume. Cause in `llarp/quic/tunnel.cpp` `on_incoming_data`: uvw's `tryWrite()` publishes an `ErrorEvent` for any negative result, including `UV_EAGAIN` once the loopback socket buffers are full (or writes are queued), and the tunnel's error handler resets the stream. Fix: call `uv_try_write` directly (EAGAIN/ENOSYS = 0 written; other errors keep the old teardown), skip it while writes are queued, and add receive-side backpressure: `Stream::hold_credit()`/`release_credit()`; `Connection::stream_receive` keeps a held stream's credit in `held_credit`; the tunnel holds once 64 KiB is queued and releases on `WriteEvent` below 32 KiB. Connection-level credit is still returned (G13). Daemon shares the code (patch regenerated).
  - Test `tools/slow-reader.py` (GET /32m.bin through `tcp`, read 2 MiB, pause, read to end; RSS every 5 s). The test SNApp now also serves `32m.bin` (`contrib/server/start.sh`). A 60 s pause did not reproduce today: the download ran at ~45 KB/s, so 60 s fit in the loopback buffers (up to ~4 MiB); 300 s does.
  - Old helper (e3230b676899), 300 s: **FAIL**, cut 20 s into the pause after 4.97 MiB (`ErrorEvent[EAGAIN]`, then EBADF/ECANCELED). New helper: **PASS**, 32 MiB, sha256 OK, no ErrorEvent, RSS +0.3 MiB over the pause. ASan: full body, sha OK, 0 reports (its RSS check is not meaningful: quarantine makes RSS climb ~20 KB/s throughout, pause or not).
  - No-pause 32 MiB download: new 427 s, old 495 s (network noise, no slowdown). Builds 0 warnings in our code (daemon: the 2 known vendored ngtcp2). Light regression with daemon 6b136d863152 on the test SNApp: e2e 7/7, outage PASS, Infinix phone e2e 7/7 (the Redmi was not connected); `call-latency direct` 0.8 % loss, median 381 ms; ws-check PASS.
  - Helpers: arm64-v8a 07e9ee9d22a4, armeabi-v7a 06bf92f63892, x86_64 993575d4c091. Daemon 6b136d863152 (on the test SNApp).

