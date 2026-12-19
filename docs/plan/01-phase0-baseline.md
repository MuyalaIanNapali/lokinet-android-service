# Phase 0: Baseline, re-strip from 0.9.16, host build, probe, gate

## Goal
This tree contains exactly the Lokinet 0.9.16 sources needed to build the embedded `liblokinet` for Android. A host build and a probe tool exist, so changes can be checked against the live mainnet within minutes. The gate (mainnet reachable, embedded-to-embedded stream works) is passed and recorded.

## Prerequisites
- Host: Linux x86_64 with `cmake`, `make`, `gcc`/`clang` (C++17/20), `pkg-config`, `git`, `patch`, `python3`, internet.
- Not available on this host and not installable (no sudo): `bison`, `flex`, `aclocal-1.16`/`automake-1.16`. Worked around in 0.4, fixed properly in Phase 1.

## Out of scope
Behaviour changes to `llarp/`.

## Deliverables
| Path | What |
|------|------|
| `~/AndroidStudioProjects/lokinet-upstream-0.9.16/` | Reference checkout (git worktree of `lokinet-upstream`), `72902c93a`, with submodules |
| this tree | Re-stripped from the reference; the 0.10 sources are removed |
| `contrib/make-patches.sh` | Patch set against the 0.9.16 reference |
| `contrib/host.sh` | Host build of the embedded library and tools |
| `contrib/host-shims/` | No-op `aclocal-1.16`, `automake-1.16`, `yacc`, `lex`, `flex`, `bison`, and a `pkg-config` wrapper that hides libcrypt. Temporary until Phase 1 |
| `tools/lokinet-probe.c` | C API probe: `connect`, `serve`, `get`, `udp-echo`, `udp-serve` |
| `tools/pair-test.sh` | Runs a serving and a client probe on mainnet and checks the results |
| `docs/plan/gate.md` | Gate record |

---

## Task 0.1: Reference checkout (done 2026-11-20)
```
git -C ~/AndroidStudioProjects/lokinet-upstream fetch --tags origin
git -C ~/AndroidStudioProjects/lokinet-upstream worktree add ../lokinet-upstream-0.9.16 72902c93a
git -C ~/AndroidStudioProjects/lokinet-upstream-0.9.16 submodule update --init --recursive --depth 1
```
Record: `origin/stable` = `72902c93a "0.9.16 version bump for dep & compilation fixes"`, 2026-10-09; `v0.9.15` = `b29ca9773`, 2026-07-09. `0.9.16` has no tag.

Do not build inside the reference checkout; use out-of-tree build directories.

## Task 0.2: Re-strip this tree from 0.9.16

Method: "let the build decide".

1. **Preserve** the non-source parts of this tree that belong to the project, by moving them aside: `docs/`, `progress.md`, `contrib/make-patches.sh`, `tools/echo-server.py`. The 0.10 tools (`tools/lokinet-probe.cpp`, `tools/tunnel-loopback-test.cpp`, `tools/CMakeLists.txt`) and the 0.10 `android/` folder are 0.10-specific; archive them under `docs/plan-0.10-abandoned/code/` for reference.
2. **Replace** everything else with a copy of the reference checkout, without any `.git` files: `rsync -a --delete --exclude .git --exclude '.git*' <ref>/ <tree>/` (with the preserved paths excluded from `--delete`).
3. **Configure for Android** in a scratch build directory using the reference's own `contrib/android-configure.sh` settings with `BUILD_LIBLOKINET=ON` and `BUILD_DAEMON=OFF` for one ABI (arm64-v8a), and build target `lokinet-shared`. If this fails, it is a Phase 1 problem. Fix only what is needed to get one successful build (for example a pinned NDK), record it in `progress.md`, and continue.
4. **Collect the used files.** Use:
   - every path in the compiler dependency files (`find build -name '*.d' -o -name 'depend.make' -o -name 'compiler_depend.make'`) that lies inside the tree;
   - every `CMakeLists.txt` and `*.cmake` file CMake read (`--trace-expand` output, or `cmake --trace-format=json-v1` and collect `file` fields);
   - files referenced by `configure_file`, `file(READ …)` and `PATCH_COMMAND` (for example `contrib/bootstrap/*.signed`, `contrib/patches/*`);
   - every `LICENSE*`, `COPYING*`, `NOTICE*` file of the kept components.
5. **Delete** everything not in that set. Exceptions, kept on purpose:
   - `include/lokinet.h` and `include/lokinet/*.h` (the public API, even if not all headers are compiled);
   - `contrib/android.sh` and `contrib/android-configure.sh` (rewritten in Phase 1);
   - `readme.md` (rewritten);
   - `LICENSE`.
6. **Rebuild from a clean build directory** for arm64-v8a. Restore any file that turns out to be missing from the reference. Repeat until it builds.
7. **Check:** `find . -name '.git*'` returns nothing; `grep -rli github` hits are only dependency download URLs and licence text.

Expected kept top-level layout: `CMakeLists.txt`, `cmake/` (subset), `crypto/` (libntrup), `llarp/` (subset), `include/`, `external/{oxen-mq (+ oxen-logging, fmt, spdlog, cppzmq), oxen-encoding, nlohmann, uvw, ngtcp2, cxxopts?, ghc-filesystem?}`, `contrib/{bootstrap, patches?, android*.sh}`, `jni/` only if used (it is the VPN wrapper, so probably not).

## Task 0.3: `contrib/make-patches.sh` against 0.9.16
Same behaviour as before (`docs/plan-0.10-abandoned/01-…md` task 0.2):
- Default reference `LOKINET_UPSTREAM=~/AndroidStudioProjects/lokinet-upstream-0.9.16`.
- Compare `llarp/`, `include/`, `crypto/`, `external/oxen-mq`, `external/oxen-encoding`, `external/uvw`, `external/ngtcp2`.
- Exclude `CMakeLists.txt` files; build-file changes the daemon needs go into the hand-written `contrib/upstream-cmake.patch`.
- Right after 0.2 it must report "no differences". The strip only deletes files, and deleted files are not emitted.

## Task 0.4: `contrib/host.sh`
- Usage `contrib/host.sh [release|debug|asan|tsan]`, building into `build-host/<variant>`.
- Arguments:
  ```
  -DBUILD_STATIC_DEPS=ON -DSTATIC_LINK=ON -DBUILD_SHARED_LIBS=OFF
  -DBUILD_LIBLOKINET=ON -DBUILD_DAEMON=OFF
  -DWITH_TESTS=OFF -DWITH_BOOTSTRAP=OFF -DNATIVE_BUILD=OFF -DWITH_SYSTEMD=OFF
  -DFORCE_OXENMQ_SUBMODULE=ON -DFORCE_OXENC_SUBMODULE=ON -DFORCE_FMT_SUBMODULE=ON
  -DFORCE_SPDLOG_SUBMODULE=ON -DFORCE_NLOHMANN_SUBMODULE=ON
  -DSUBMODULE_CHECK=OFF -DWITH_LTO=OFF -DLOKINET_BUILD_TOOLS=ON
  -DZLIB_MIRROR=https://github.com/madler/zlib/releases/download/v1.2.13   (H1, until Phase 1)
  -DPKG_CONFIG_EXECUTABLE=$root/contrib/host-shims/pkg-config-nocrypt      (H3, until Phase 1)
  ```
  The `asan`/`tsan` variants add `-DXSAN=address,undefined` or `-DXSAN=thread` with a Debug build.
- Prepends `contrib/host-shims` to `PATH` (H2, until Phase 1).
- Gate experience: the static build of every dependency took about 10 minutes on this host.

## Task 0.5: `tools/lokinet-probe.c`
A C program using only `include/lokinet.h`, which also documents C API usage. It replaces the gate prototype (`probe09.c` in the scratchpad).

Common options:
- `--ready-timeout SEC` (default 240)
- `--log-level LEVEL` (default `info`; logs go to stderr through `lokinet_set_logger`)
- `--netid lokinet|gamma` (default `lokinet`, which is mainnet)
- `--bootstrap FILE` (repeatable, passed to `lokinet_add_bootstrap_rc`)

Subcommands:
| Subcommand | Does | Prints |
|-----------|------|--------|
| `connect` | Start and wait for ready | `READY <ms> <addr>.loki` |
| `serve PORT[,PORT…] SECONDS` | `lokinet_inbound_stream` per port; hold | `SERVING <addr>.loki` |
| `get ADDR.loki:PORT PATH [--count N] [--reuse]` | One `lokinet_outbound_stream`; N HTTP/1.0 GETs on separate TCP connections through the same local port (`--reuse` reuses the tunnel) | Per request: status line, bytes, time to first byte, time to EOF |
| `udp-serve PORT SECONDS` | `lokinet_udp_bind` with an echoing flow handler | `UDP-SERVING <addr>.loki:PORT` |
| `udp-echo ADDR.loki:PORT [--count N] [--size B] [--interval MS]` | `lokinet_udp_establish` and `lokinet_udp_flow_send`; matches replies | min / median / p95 / max RTT, jitter, loss |

Exit codes: 0 ok, 1 fail, 2 not ready in time, 64 usage.

Measuring time to first byte and time to EOF separately makes G1 visible: the gap shows a close that never arrived.

Build it from `tools/CMakeLists.txt` when `LOKINET_BUILD_TOOLS=ON`, linking `lokinet-shared`. On Android, build it as a plain executable for `adb shell` use in Phase 4. The `.so` must then sit next to it and be found through `LD_LIBRARY_PATH`.

## Task 0.6: `tools/pair-test.sh`
`tools/pair-test.sh BUILD_DIR` does the following:
1. Starts `tools/echo-server.py --tcp 18081 --udp 18082 --bind 127.0.0.1` and a static HTTP server on `127.0.0.1:18080` serving `index.html` and a 1 MiB random file, with its hash.
2. Starts `lokinet-probe serve 18080,18081 900` and `udp-serve 18082 900` in one instance, waits for `SERVING`, and reads the address.
3. Starts a client instance: `get addr:18080 /index.html --count 3 --reuse`, `get addr:18080 /1m.bin`, `udp-echo addr:18082 --count 50`.
4. Prints a PASS/FAIL table, keeps both logs, and kills everything.

This is the regression test for Phase 3 and later. It needs mainnet, so it is slow (about 2–3 minutes for both instances to become ready). There is no offline equivalent for 0.9 without writing a fake network, which is out of scope.

## Task 0.7: Gate (done 2026-11-20: PASS)
Record the gate run in `docs/plan/gate.md`: ready times, the two-instance HTTP result, and findings G1–G8.

## Verification checklist
- [ ] Reference checkout at `72902c93a` with submodules
- [ ] Tree re-stripped; one Android ABI builds `liblokinet.so` from a clean build directory
- [ ] `find . -name '.git*'` returns nothing
- [ ] `make-patches.sh` reports no differences
- [ ] `host.sh release` and `debug` build
- [ ] `lokinet-probe` builds on host and for Android
- [ ] `pair-test.sh` runs; the baseline result (with G1 and G3 failing) is recorded in `progress.md`
- [ ] `gate.md` written

## Exit criteria
All boxes ticked.

## Log
(dated notes go here)
