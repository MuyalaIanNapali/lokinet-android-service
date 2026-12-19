# Phase 2: Compiler clean-up of the compiled code

## Goal
The code that is actually compiled builds without warnings on NDK r30 clang and on the host compiler, with warnings as errors, and runs clean under AddressSanitizer and UndefinedBehaviorSanitizer on host. After this, a new warning or sanitizer report means a new problem.

## Prerequisites
- Phase 1 done (stable flags and toolchain).

## Out of scope
- Behaviour changes. Every edit here must be behaviour-preserving, except the two explicitly listed (log levels, and `assert` with side effects).
- Third-party code under `external/`. Warnings there are silenced per target, not fixed.
- Files not compiled in embedded mode.

## Constraint
These edits touch `llarp/` and therefore end up in the server patch set. That is acceptable (they are correct for the daemon too) but keep each edit minimal: fix the warning on its line, don't restructure.

## Which files are compiled
From `llarp/CMakeLists.txt` with `LOKINET_FULL=OFF`:

```
crypto/{crypto,key_manager,keys,types}.cpp
handlers/session.cpp
messages/{common,dht,fetch,path}.cpp
context.cpp
link/{connection,endpoint,link_manager}.cpp
router/router.cpp
session/session.cpp
util/{buffer,file,logging,mem,str,time,zstd}.cpp
util/thread/{queue_manager,threading}.cpp
contact/{client_contact,client_intro,contactdb,relay_contact,router_id,sns}.cpp
net/{ip_packet,policy,utils}.cpp
address/{address,ip_range,utils}.cpp
ev/{fd_poller,tcp}.cpp
dns/srv_data.cpp
nodedb.cpp, profiling.cpp
config/{config,definition,ini}.cpp
path/{build_stats,hopid,path,path_context,path_handler,transit_hop}.cpp
lokinet.cpp
```
plus the generated `constants/version.cpp` and `nodedb-bootstraps.cpp`, and every header these include.

---

## Task 2.1: Get an honest warning list

1. In `CMakeLists.txt`, `warning_flags` is currently `-Wall -Wextra -Wno-unknown-pragmas -Wno-unused-function -Werror=vla` plus `-Wno-unknown-warning-option` (clang) and `-Wno-deprecated-declarations`. Temporarily remove `-Wno-deprecated-declarations` and `-Wno-unused-function`.
2. Build one Android ABI and the host debug variant with `make … 2>&1 | tee build.log` (no `-j`, so warnings are not interleaved).
3. Produce a table: `grep -E "warning:" build.log | grep -E "llarp/|include/|android/|tools/" | sed -E 's/.*\[(-W[^]]+)\].*/\1/' | sort | uniq -c | sort -rn`, and the same grouped by file.
4. Save it as `docs/plan/warnings-baseline.txt`.

Known starting point (three-ABI build, all code including third party): 34 implicit-fallthrough, 19 unterminated-string-initialization, 17 sign-compare, 12 unused-parameter, 6 unused-value, 6 unused-function, 6 parentheses-equality, 6 missing-variable-declarations, 4 unused-lambda-capture, 4 strict-prototypes, 2 unused-private-field; plus 921 `-Wunused-command-line-argument` from dependency configure scripts, which are not ours. Many of the counted ones are probably in gnutls/nettle/libevent; step 3 separates them.

## Task 2.2: Fix warnings in our code

How to fix each class:

| Warning | Fix |
|---------|-----|
| `-Wimplicit-fallthrough` | If the fall-through is intended, add `[[fallthrough]];`. If not, it is a bug: add `break;` and note it in `00-findings.md`. |
| `-Wsign-compare` | Make the two sides the same signedness at the declaration (prefer `size_t` for sizes and indices). Use a cast only at API boundaries (for example libevent returning `int`/`ssize_t`), after checking for negative values. |
| `-Wunterminated-string-initialization` | Arrays initialised from string literals that exactly fill them (typical for fixed-size keys or tags). Change to `std::array<char, N>`/`std::string_view` constants, or size the array `N+1`, whichever keeps the bytes used on the wire identical. Check each one against where the array is serialised. |
| `-Wunused-parameter` | Remove the parameter name or mark `[[maybe_unused]]`. |
| `-Wunused-lambda-capture`, `-Wunused-private-field`, `-Wunused-function`, `-Wunused-value` | Delete the unused thing. For captures of `this` in `tcp.cpp:162–164`-style lambdas, check the capture isn't a missing use. |
| `-Wparentheses-equality` | Remove the extra parentheses; confirm `==` was intended. |
| `-Wmissing-variable-declarations` | Add `static` or move into an anonymous namespace. |
| `-Wdeprecated-declarations` | See 2.3. |

## Task 2.3: Deprecated API use

After removing `-Wno-deprecated-declarations`, expected sources:
- **libquic**: functions marked `[[deprecated]]` in `external/oxen-libquic/include/oxen/quic/*.hpp`. Replace with the documented successor.
- **fmt 11**: implicit conversions and `fmt::format` of types without formatters; `fmt::localtime`; `FMT_STRING` on runtime strings. Use `fmt::runtime` only where the format string truly is runtime.
- **C++20 standard library**: `std::is_pod`, `std::result_of`, `std::aligned_storage`, volatile compound assignment, `std::shared_ptr::unique`.
- **Bionic / libsodium**: old function names.

List each one found in the Log with its replacement. If a deprecated libquic call has no replacement in the pinned libquic version, silence it locally with a `#pragma clang diagnostic` pair and a comment, not globally.

Then keep the flag removed. `LOKINET_WARN_DEPRECATED` in `CMakeLists.txt` becomes meaningless; delete the option.

## Task 2.4: Log level corrections (finding A15)

Change these from `critical` to the level shown. This is a deliberate behaviour change (log output only).

| File:line | Message | New level |
|-----------|---------|-----------|
| `session/session.cpp:68`, `:72` | `TCPTunnel::reset()` / `END` | delete |
| `ev/tcp.cpp:86` | `TCP Connection encountered error from bufferevent` | `warning`, and include `evutil_socket_error_to_string(EVUTIL_SOCKET_ERROR())` |
| `ev/tcp.cpp:120` | `TCP LISTENER RECEIVED ERROR CODE` | `error` |
| `ev/tcp.cpp:80` | `TCP connect operation finished!` (`info`) | `debug` |

Then `grep -rn "log::critical" llarp --include=*.cpp` over the compiled files and review each: `critical` should mean "Lokinet cannot continue". Leave anything that mentions `TODO FIXME` (for example `link_manager.cpp:436`) as is and list it in `00-findings.md` section F.

## Task 2.5: `assert` audit (finding D4)

Release builds define `NDEBUG`, so `assert(expr)` disappears along with any side effect in `expr`.

- `grep -rn "assert(" llarp --include=*.cpp --include=*.hpp` over the compiled files.
- For each, check whether the expression calls a non-`const` function or does I/O. Known: `context.cpp:46` `assert(loop->call_get([] { return 42; }) == 42);` (harmless: it only round-trips the loop, but move the call out of the assert so both build types behave the same).
- Also check the reverse problem: asserts that guard against conditions which can really occur at run time from network input (for example `assert(conn)` on a pointer derived from a callback argument, `tcp.cpp:42`, `:66`, `:107`). Those must be real checks with an early return. Network-reachable asserts are S2: list them in `00-findings.md`.

## Task 2.6: Warnings as errors

- `LOKINET_WARNINGS_AS_ERRORS` exists (`CMakeLists.txt`, adds `-Werror -Wno-error=array-bounds`). It is applied through `lokinet-base-internal_warnings`, which only our targets link, so third-party code is not affected. Confirm with `make VERBOSE=1` that an `external/` compile line has no `-Werror`.
- Set `-DLOKINET_WARNINGS_AS_ERRORS=ON` in `contrib/android-configure.sh` and `contrib/host.sh`.
- Make `android/` and `tools/` targets link `lokinet-base-internal` so they get the same flags.
- Third-party noise: for in-tree third-party targets (`quic`, `oxenc`, `oxen-logging`, `fmt`, `spdlog`) nothing is needed (they don't get our flags). For the autotools dependencies add `-w` to `deps_CFLAGS` in both `StaticBuild.cmake` files so the log is readable.
- The 921 `-Wunused-command-line-argument` lines come from passing linker flags on compile lines in dependency configure runs; `-w` hides them. If they come from our own targets instead, find the flag (likely `-fstack-protector` or a `-Wl,` option in `CMAKE_C_FLAGS`) and move it to the link options.

## Task 2.7: Sanitizer and hardening builds

Host (`contrib/host.sh asan`, from Phase 0):
- Run `tunnel-loopback-test` and `lokinet-probe connect` + `hold 120` under ASan+UBSan with `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1` and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`.
- Triage every report: fix if it is in `llarp/`; if in a dependency, record and add a narrowly scoped suppression file `contrib/sanitizer-suppressions.txt`.
- Add a `tsan` variant (`-DLOKINET_XSAN=thread`) and run the same. The design is single-loop, so any data race report is a real finding (public API functions touching router state off-loop are the likely source; see `lokinet.cpp`).

Android debug builds:
- Add `-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE` for `BUILD_TYPE=Debug` (bounds-checked `operator[]`, iterator checks in libc++).
- Document in `readme.md` how to run an HWASan build on arm64 (`-fsanitize=hwaddress`, needs Android 14+ and `wrap.sh`); do not make it part of the default build.

Release builds (both platforms): confirm these are on, add if missing: `-fstack-protector-strong`, `-D_FORTIFY_SOURCE=2`, `-Wl,-z,relro,-z,now`, `-Wl,-z,noexecstack`. The NDK toolchain sets most by default; check with `llvm-readelf -dW` (`BIND_NOW`, `RELRO`) and `-lW` (`GNU_STACK` is `RW`).

## Task 2.8: Formatting baseline (optional)

`.clang-format` and `.clang-tidy` are still in the tree. Do **not** reformat `llarp/` (it would bloat the server patch). Use `clang-format` only on new files (`android/`, `tools/`) and add `contrib/format-new.sh` that formats exactly those directories.

## Verification checklist
- [ ] `docs/plan/warnings-baseline.txt` exists.
- [ ] Clean build of all three ABIs with `LOKINET_WARNINGS_AS_ERRORS=ON` succeeds.
- [ ] `contrib/host.sh debug` with the host compiler (gcc and, if installed, clang) succeeds with warnings as errors.
- [ ] `grep -c "warning:" build.log` for our directories is 0.
- [ ] `-Wno-deprecated-declarations` and `-Wno-unused-function` are gone from `CMakeLists.txt`.
- [ ] ASan+UBSan: `tunnel-loopback-test` produces no sanitizer report (test cases may still fail functionally until Phase 3); `lokinet-probe connect` and `hold 120` are clean or every report is triaged in the Log.
- [ ] TSan run triaged.
- [ ] `contrib/make-patches.sh` output reviewed: every hunk is a warning fix, a log-level change or an assert fix. No reformatting hunks.
- [ ] The patch applies to `lokinet-upstream` (`patch -p1 --dry-run`), and the upstream tree still compiles its embedded-relevant files (full daemon build happens in Phase 6; a syntax check with the host build of this tree is enough here).

## Exit criteria
All boxes ticked.

## Risks and fallbacks
- A warning fix changes behaviour by accident (typically sign changes or a "fixed" fall-through). Mitigation: the review step in the checklist, and the probe run.
- A deprecation can't be removed without updating libquic: suppress locally with a comment; do not update libquic (it must match the server).
- The host compiler reports different warnings from NDK clang: fix both; if a GCC-only false positive remains (the existing `-Wno-stringop-overflow` handling shows this happens), suppress it for GCC only.

## Log
(dated notes go here)
