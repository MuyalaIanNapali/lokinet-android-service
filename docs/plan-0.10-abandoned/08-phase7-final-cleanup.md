# Phase 7: Final clean-up

## Goal
The tree contains only what the Android embedded library uses, the build files have no dead branches, and the documentation describes what exists. This is done last so that the patch set against upstream stays small and reviewable while the protocol work (Phases 3–6) is in progress.

## Prerequisites
- Phase 6 ended with a "go".
- The patch set is final for now: run `contrib/make-patches.sh` and keep a dated copy of the result (`patches/0001-lokinet-android.patch` and `SERIES`) before deleting anything. After this phase, files removed here simply no longer appear in new patches; `make-patches.sh` already ignores files that exist only upstream.

## Out of scope
- Any behaviour change.
- Reformatting or renaming inside files that stay (they are still diffed against upstream).

## Method for every deletion
"Remove, build, restore what breaks":
1. Delete a group of files.
2. Clean build for one Android ABI and the host debug variant.
3. If a compile error names a missing header, restore that header from `~/AndroidStudioProjects/lokinet-upstream` and note it in the Log.
4. Run `tunnel-loopback-test` and `lokinet-probe connect` after each group.

---

## Task 7.1: Remove full-mode sources that are never compiled

Not compiled when `LOKINET_FULL=OFF` (from `llarp/CMakeLists.txt`):

| Group | Files | Expected headers to keep |
|-------|-------|--------------------------|
| RPC | `llarp/rpc/*` | Possibly none. `router.hpp:173` mentions RPC members under `#ifndef LOKINET_EMBEDDED_ONLY`; check the include guards. |
| Exit auth | `llarp/auth/*.cpp` | `auth/*.hpp` if `config.hpp` or `handlers/session.hpp` include them (`_auth_tokens`, `exit_auths` are referenced at `handlers/session.cpp:36`). |
| Linux platform | `llarp/linux/*` | None. |
| Consensus | `llarp/consensus/reachability_testing.*` | Header if `router.hpp` includes it unconditionally. |
| Route poker | `llarp/router/route_poker.*` | Header if `router.hpp` includes it. |
| TUN handler | `llarp/handlers/tun.cpp` | **Keep `handlers/tun.hpp`**: it defines the `traffic_type` constants (`tun.hpp:15–20`) used by `session.cpp`. Better: move those constants into a new small header `llarp/session/traffic_type.hpp` and include it from both. That is a file move visible in the patch; do it only if the daemon patch can carry it cleanly, otherwise keep `tun.hpp` and `tun_base.hpp`. |
| VPN | `llarp/vpn/*.cpp`, platform headers (`android.hpp`, `linux.hpp`, `win32.*`) | `vpn/platform.hpp`, `vpn/packet_router.hpp` if included by `router.hpp`/`context.cpp` (`context.cpp:54` uses `llarp::vpn::Platform` as a type). |
| DNS server | `llarp/dns/{message,name,platform,question,rr,serialize,server,nm_platform,sd_platform}.*` | `dns/srv_data.*` is compiled and stays; keep whatever it includes. |
| Platform net | `llarp/net/posix.cpp`, `net/win32.cpp`, `net/net_if.hpp` | `net/platform.hpp` (`platform.hpp:24` documents the embedded case). |
| Service manager | `llarp/util/nop_service_manager.cpp`, `util/service_manager.hpp` users | `context.cpp:8` includes `service_manager.hpp`; its use is behind `#ifndef LOKINET_EMBEDDED_ONLY`. Keep the header or guard the include. |
| Egress router | `llarp/vpn/egres_packet_router.cpp` | — |
| Misc | `llarp/app.xml`, `llarp/win32`-related leftovers such as `constants/` entries only used by Windows | — |

Before deleting each group, list the candidates precisely with: compiled set = the `.cpp` files named in `llarp/CMakeLists.txt` outside `if(LOKINET_FULL)` blocks; then `comm` against `find llarp -name '*.cpp'`. For headers, generate the true include set from a build: add `-H` (or use the `.d` dependency files CMake/Make already write under `build-host/debug/llarp/CMakeFiles/*/*.d`) and collect every `llarp/…` path; any header not in that set and not needed by the daemon patch can go.

## Task 7.2: Simplify `llarp/CMakeLists.txt`

- Remove every `if(LOKINET_FULL) … endif()` block and the `lokinet-rpc`, `lokinet-exit-auth`, `lokinet-platform` libraries.
- Remove `lokinet-libcrypt` (and its stub in `external/CMakeLists.txt` from Phase 1).
- Remove the Windows install rule and the `LOKINET_VERSION_SO` block if not already gone.
- Consider collapsing the many small static libraries (`lokinet-cryptography`, `-utils`, `-contact`, `-ip`, `-addressing`, `-dns`, `-nodedb`, `-config`, `-path`, `-core-utils`, `-core`) into one `liblokinet` target. They exist to manage link order between optional parts; with one configuration that reason is gone. Do this only if the build stays correct and incremental build time doesn't get worse.
- Remove `file(GLOB_RECURSE docs_SRC …)` / `DOCS_SRC` (was for the deleted docs build).
- Since this file now diverges completely from upstream, confirm `contrib/make-patches.sh` excludes it (it does by default) and that `contrib/upstream-cmake.patch` is still the only build-file change for the daemon.

In the top-level `CMakeLists.txt`: remove the `LOKINET_FULL` / `LOKINET_DAEMON` cache variables and the `LOKINET_EMBEDDED_ONLY` definition's condition (always define it).

## Task 7.3: Remove dead code inside compiled files (carefully)

Only these, and only as pure deletions:
- `#if 0 … #endif` blocks in `llarp/link/link_manager.cpp` (lines 138 and 440 originally) and any remaining in compiled files (`grep -rn "#if 0" llarp`). The one in `session.cpp` was replaced in Phase 3.
- Commented-out function bodies and declarations that refer to removed features.
- `#ifndef LOKINET_EMBEDDED_ONLY` blocks: **leave them**. They are small, they keep the files close to upstream, and the daemon patch depends on the same lines.

Each deletion shows up in the server patch. That is acceptable for `#if 0` blocks (dead for the daemon too), but review the patch afterwards and drop any hunk that is not clearly dead code upstream as well.

## Task 7.4: Third-party trees

- `external/oxen-libquic/`: delete what the build doesn't use: `liboxenquic.pc.in` (if `CMakeLists.txt` no longer references it), `cmake/cross/`, `cmake/FindXXX.cmake.template`, `cmake/check_submodule.cmake` (and the guarded call), `readme.md` may stay for attribution. Keep `LICENSE`.
- `external/oxen-libquic/external/oxen-logging/{fmt,spdlog}`: keep `include/`, `src/`, `CMakeLists.txt`, `cmake/`, `support/cmake` (fmt), `LICENSE*`; delete `README`, changelogs, contribution guides, `INSTALL`.
- `external/oxen-libquic/external/oxen-encoding`, `oxen-logging`: delete `.pc.in` files and `utils/` if unreferenced.
- `external/nlohmann`: already minimal after Phase 1.
- Every third-party licence file must remain. Add `THIRD-PARTY-LICENSES.md` at the root listing each bundled or statically linked component, its licence, and where the text is: oxen-libquic, oxen-encoding, oxen-logging, fmt, spdlog, nlohmann/json, ngtcp2, gnutls (LGPL), nettle (LGPL/GPL), gmp (LGPL/GPL), libtasn1, libevent, libsodium, zstd, and (if still used) libidn2, libunistring, libiconv. Lokinet itself is GPLv3; the combined library is therefore GPLv3, which the app's distribution has to respect. State that plainly in the file so it is not overlooked.
- Update `external/LOCAL-CHANGES.md`.

## Task 7.5: Repository hygiene

- Root: remove `.clang-tidy` if unused; keep `.clang-format` (used for new files).
- `contrib/`: should contain only `android.sh`, `android-configure.sh`, `android-run.sh`, `host.sh`, `fetch-deps.sh`, `check-elf.sh`, `make-patches.sh`, `build-daemon.sh`, `upstream-cmake.patch`, `ndk-version`, `format-new.sh`, `sanitizer-suppressions.txt`, `bootstrap/testnet.signed`, `server/`.
- `cmake/`: only modules that are included.
- Add a root `.gitignore`-equivalent note is unnecessary (no git); instead make sure `build-android/`, `build-host/`, `deps-cache/` contents are clearly disposable: mention in `readme.md`.
- Final sweep for leftovers: `grep -rniE "win32|_WIN32|__APPLE__|systemd|jemalloc|oxenmq|unbound" --include=CMakeLists.txt --include=*.cmake --include=*.sh .` and review each hit. In `.cpp`/`.hpp` files `#ifdef _WIN32` branches stay (upstream parity).

## Task 7.6: Documentation

Rewrite `readme.md`:
1. What this is, and its status (0.10 testnet only; no mainnet; based on upstream `dev` `50054886` plus local patches).
2. Build: prerequisites, `contrib/android.sh`, `contrib/host.sh`, options (`ABIS`, `NDK`, `ANDROID_API`, `BUILD_TYPE`), offline cache.
3. C++ API reference: `Options`, constructors, `on_connected`/`on_disconnected`, `establish_tcp`/`establish_udp` (+ blocking), `close_tunnel`, `network_changed`, `status`, logging functions; threading rules.
4. JNI contract: pointer to `android/README.md`.
5. Configuration: the `[paths]` table from Phase 4, `tcp-tunnel-ports`, `tcp-tunnel-target`, bootstrap format.
6. Server: pointer to `contrib/server/README.md`; how to regenerate and apply the patch set; the rule that client and server must be built from the same base commit and patch set.
7. Testing: tools, the loopback test, the end-to-end script.
8. Security notes: tunnel ports bind to loopback only; allow-list on the receiving side; logging at debug reveals addresses; testnet anonymity caveat.
9. Licence.

Move `docs/plan/` to `docs/history/plan-2026-11/` or leave in place with a banner at the top of its `README.md` saying it is complete; keep `00-findings.md` as the record of what was fixed.

Update the project memory files (both the Lokinet project memory and the app's project's `lokinet-transport-design.md`) with: final API names, the JNI class name, the config option names, the chosen hop settings, and the test server address.

## Task 7.7: Final verification run

Everything, from clean:
- [ ] `rm -rf build-android build-host`, then `contrib/android.sh` for all ABIs (with warnings as errors) and `contrib/host.sh release|debug|asan`.
- [ ] `contrib/check-elf.sh` for each ABI.
- [ ] `tunnel-loopback-test` all cases under ASan.
- [ ] `tools/e2e.sh` checks 1–16 against the test server.
- [ ] Instrumented tests on emulator and one device.
- [ ] `contrib/make-patches.sh`, then `contrib/build-daemon.sh` from a fresh copy of upstream: applies with no rejects and builds.
- [ ] File count and tree size recorded (was 598 files, 8.0 MB before this plan).
- [ ] Library sizes recorded per ABI.
- [ ] `grep -rn "TODO FIXME" llarp` over compiled files reviewed; anything that affects the app is in `00-findings.md` with a status.

## Exit criteria
All boxes ticked; `00-findings.md` has a status for every row.

## Risks and fallbacks
| Risk | Fallback |
|------|----------|
| A deleted header is needed by the daemon patch context | It isn't: the daemon is built from upstream, which still has every file. Only files in this tree are deleted. |
| Collapsing libraries changes link order and breaks static initialisation | Keep the separate libraries; the simplification is optional |
| Clean-up introduces a behaviour change unnoticed | The final verification run is the full test set; do the clean-up in the small groups listed and test after each |
| A future resync with upstream becomes harder after deletions | Accepted. The pristine clone plus the patch set is the resync path: re-strip from a newer upstream using this plan's file lists, then apply the patch set |

## Log
(dated notes go here)
