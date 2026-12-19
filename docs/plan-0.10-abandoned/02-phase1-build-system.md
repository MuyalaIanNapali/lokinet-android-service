# Phase 1: Build system and toolchain

## Goal
One clean, reproducible build for Android and host with current tools, no workaround flags, no dead build code, and dependencies at current stable versions.

## Prerequisites
- Phase 0 done: `contrib/host.sh` and `lokinet-probe` exist, so each change can be checked.

## Out of scope
- No change to `llarp/` source files (except deleting `llarp/android/`).
- No removal of full-mode *source* files; that is Phase 7.

## Files touched
`CMakeLists.txt`, `cmake/StaticBuild.cmake`, `cmake/*.cmake` (some deleted), `external/CMakeLists.txt`, `external/oxen-libquic/cmake/StaticBuild.cmake`, `external/nlohmann/` (replaced), `contrib/android-configure.sh`, `contrib/android.sh`, `contrib/host.sh`, `readme.md`.

A reminder that applies throughout: files under `external/oxen-libquic/` are third-party. Keep every edit there small and list each one in `external/LOCAL-CHANGES.md` (new file, task 1.9) so a future libquic update can re-apply them. Existing local edits to record there: GMP mirror added, `--with-pic` for libevent, llvm tool variables for Android, submodule check guarded on `.git`.

---

## Task 1.1: Top-level `CMakeLists.txt`

Current state and changes:

| Lines (approx.) | Now | Change |
|------|-----|--------|
| 1 | `cmake_minimum_required(VERSION 3.13...3.24)` | `cmake_minimum_required(VERSION 3.22...4.2)`. 3.22 is what Android Studio's bundled CMake has provided for years; the upper bound opts in to current policies. |
| 3–7 | `cmake_policy(SET CMP0135 OLD)` | Delete. In `build_external()` (both `StaticBuild.cmake` files) pass `DOWNLOAD_EXTRACT_TIMESTAMP ON` to `ExternalProject_Add`, which is the supported way to get the same behaviour. |
| options block | `LOKINET_AVX2`, `LOKINET_JEMALLOC`, `LOKINET_COVERAGE`, `LOKINET_PEERSTATS`, `LOKINET_STRIP`, `CROSS_PLATFORM`, `CROSS_PREFIX`, `LOKINET_VERSION_SO` | Delete each option and the code that reads it. Keep: `LOKINET_NATIVE_BUILD` (host only), `LOKINET_XSAN`, `LOKINET_WARNINGS_AS_ERRORS`, `LOKINET_DEBUG_PATH_SEED`, `LOKINET_WARN_DEPRECATED`, `BUILD_STATIC_DEPS`, `STATIC_LINK`, `BUILD_SHARED_LIBS`, the two `LOKINET_BOOTSTRAP_FALLBACK_*` paths, `LOKINET_BUILD_TOOLS`. |
| `LOKINET_XSAN` block | Only modifies `CMAKE_CXX_FLAGS_DEBUG` | Also add to `CMAKE_C_FLAGS_DEBUG`, so C dependencies built in-tree are covered. |
| sodium block | pkg-config or download logic with three modes | Keep as is; it is used by the host system-deps fallback. |
| `if (NOT BUILD_STATIC_DEPS)` block | Requires `libunbound` and checks `libsystemd` | Delete the whole block: unbound and systemd are full-mode only. |
| `WITH_SYSTEMD` block | Links `PkgConfig::SD` | Delete. |
| jemalloc block | pkg-config lookup | Delete. |
| `if(ANDROID)` near the end | `set(ANDROID_PLATFORM_SRC android/ifaddrs.c)` | Delete that line (task 1.5). Keep `target_link_libraries(lokinet-base INTERFACE log)` and the `ANDROID` definition. |
| second `find_package(PkgConfig REQUIRED)` | Duplicate | Delete. |
| compile flags | `-march=nocona -mtune=haswell -mfpmath=sse` for non-native x86 | Keep for host; not applied on Android (`NON_PC_TARGET`). |
| end | `add_subdirectory(llarp)`, `android` | Add `tools` behind `LOKINET_BUILD_TOOLS` (done in Phase 0). |

Then delete the cmake modules that are no longer included anywhere: check each of `cmake/libatomic.cmake`, `cmake/TargetArch.cmake`, `cmake/add_import_library.cmake`, `cmake/target_link_libraries_system.cmake`, `cmake/MacroEnsureOutOfSourceBuild.cmake`, `cmake/unix.cmake`, `cmake/DownloadLibSodium.cmake`, `cmake/enable_lto.cmake`, `cmake/GenVersion.cmake`, `cmake/Version.cmake` with `grep -rn "<name>" --include=CMakeLists.txt --include=*.cmake .` and remove those with no remaining user. `Version.cmake` and `GenVersion.cmake` stay (they generate `constants/version.cpp`); remove the `WIN32` part of `Version.cmake`.

## Task 1.2: NDK tool paths (finding E1)

In `cmake/StaticBuild.cmake` (the `if(ANDROID)` block, about lines 114–159) and the equivalent block in `external/oxen-libquic/cmake/StaticBuild.cmake` (about lines 143–185):

- Replace every `${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin` with `${ANDROID_TOOLCHAIN_ROOT}/bin`. `ANDROID_TOOLCHAIN_ROOT` is set by the NDK's `android.toolchain.cmake` and already includes the right host tag. libquic's file already uses it for `deps_cc`; make the rest consistent.
- Remove the now-unused `deps_ld` and the old `<triple>-ar` / `-ranlib` assignments; keep the `llvm-ar`, `llvm-ranlib`, `llvm-nm`, `llvm-strip` settings added during the strip.
- `contrib/android-configure.sh` line that writes the `llvm-strip` command into the generated Makefile: compute the host tag with `ls "$NDK/toolchains/llvm/prebuilt" | head -n1` instead of hard-coding `linux-x86_64`.

## Task 1.3: Remove full-mode dependency rules (finding E4)

In `cmake/StaticBuild.cmake`:
- Delete the version/mirror/hash variables for `EXPAT`, `UNBOUND`, `SQLITE3`, `ZMQ`, `ZLIB` (about lines 12–59, keep `SODIUM` and `ZSTD`).
- Delete the `if(LOKINET_PEERSTATS)` block and the whole `if(LOKINET_FULL) … endif(LOKINET_FULL)` block (about lines 253–323).
- Delete the Windows (`_winver`, `cross_rc WINDRES`), Apple (`CMAKE_OSX_DEPLOYMENT_TARGET`, `apple_*`) and `ARCH_TRIPLET` cross-compile branches that are not Android.
- Keep: `expand_urls`, `build_external`, `add_static_target`, the Android block, sodium, zstd.

After this the file should be roughly 150 lines.

In `external/CMakeLists.txt`: delete the libcrypt block (`WITH_LIBCRYPT`, about lines 36–60) and replace it with an empty `add_library(lokinet-libcrypt INTERFACE)` because `llarp/CMakeLists.txt:296` links it. (The target itself is removed in Phase 7.)

## Task 1.4: Offline dependency cache (finding E6)

Both `StaticBuild.cmake` files already support `LOCAL_MIRROR` (a directory or URL tried before the upstream URL).

- Add `deps-cache/` at the tree root (empty, with a one-line `README`).
- `contrib/android-configure.sh` and `contrib/host.sh`: pass `-DLOCAL_MIRROR=$root/deps-cache` when the directory exists.
- New `contrib/fetch-deps.sh`: reads the `*_SOURCE`, `*_MIRROR` and `*_HASH` variables for sodium, zstd (this tree) and ngtcp2, gnutls, nettle, gmp, libtasn1, libevent and, until task 1.8, libiconv, libunistring, libidn2 (libquic). Simplest robust implementation: run CMake in script mode on a tiny file that includes both `StaticBuild.cmake` variable sections and prints `name url hash`, then `curl` each into `deps-cache/` and verify the SHA.
- Check how `expand_urls` treats a local directory: it must produce a `file://` URL or a plain path that `ExternalProject_Add` accepts. Fix it if it only handles `http` mirrors.

Result: the first build needs the network; later clean builds do not, and a dead mirror is no longer fatal.

## Task 1.5: Remove the private `ifaddrs` (finding D3)

- Delete `llarp/android/ifaddrs.c` and `llarp/android/ifaddrs.h`.
- In `llarp/CMakeLists.txt` the reference is inside `if (LOKINET_FULL) … if (ANDROID)` (line 127–129); delete those three lines. This is the one `llarp/` build-file edit in this phase.
- `grep -rn "android/ifaddrs" llarp` must return nothing afterwards (there may be an include in `llarp/net/posix.cpp`, which is full-mode only; leave that file alone and note it for Phase 7).

## Task 1.6: nlohmann/json update (finding E2)

- Replace `external/nlohmann/` with the 3.12.0 release (or newer). Only these parts are needed: `CMakeLists.txt`, `cmake/`, `include/`, `LICENSE.MIT`, `nlohmann_json.natvis` if the CMake file references it. Do not bring `tests/`, `docs/`, `tools/`, `.github/`.
- 3.12 declares a modern CMake minimum, which removes the need for `-DCMAKE_POLICY_VERSION_MINIMUM=3.5`. Delete that flag from `contrib/android-configure.sh`, `contrib/host.sh`, and from `_cmake_cross_args` in `cmake/StaticBuild.cmake`.
- Then configure once and look for any other "Compatibility with CMake < 3.5" error. Current minimums of the other subprojects: oxen-encoding 3.10, oxen-logging 3.15, spdlog 3.10, fmt 3.8, libquic 3.13: all fine. zstd's own CMake (built through `DEFAULT_CMAKE`) must be checked; if it still needs the flag, keep the flag only in `_cmake_cross_args` with a comment.

## Task 1.7: Dependency version updates

Method, the same for each dependency:
1. Look up the latest stable release and its checksum from the project's own release page.
2. Change `<NAME>_VERSION` and `<NAME>_HASH` (and the mirror path if it embeds the version).
3. `contrib/fetch-deps.sh`, then `contrib/host.sh release` from clean, then `lokinet-probe connect` and `udp-echo` (if the testnet is usable) or `tunnel-loopback-test`.
4. Build one Android ABI.
5. If it fails and the fix is not obvious within an hour, revert that one dependency and note it in the Log.

Order (most isolated first):

| Dependency | File | Current | Notes |
|-----------|------|---------|-------|
| zstd | `cmake/StaticBuild.cmake` | 1.5.7 | Probably already latest |
| libsodium | `cmake/StaticBuild.cmake` | 1.0.20 | Check for 1.0.21 |
| libtasn1 | libquic `StaticBuild.cmake` | 4.20.0 | |
| nettle | libquic | 3.10.2 | Must stay compatible with the gnutls version |
| gmp | libquic | 6.3.0 | Latest; two local patches in `utils/build_scripts/` are tied to this version |
| gnutls | libquic | 3.8.10 | Check release notes for raw-public-key and QUIC API changes; the Android timezone patch in `utils/build_scripts/` must still apply |
| ngtcp2 | libquic | 1.15.0 | libquic is written against a specific ngtcp2 API. Only take a newer 1.x if libquic compiles unchanged; do not port libquic. |
| libevent | libquic | 2.1.12-stable | Latest stable; no change |
| fmt | `external/oxen-libquic/external/oxen-logging/fmt` | 11.1.4 | Replace the folder contents with the release; check oxen-logging builds |
| spdlog | `…/oxen-logging/spdlog` | 1.15.x | Must be a version that supports the chosen fmt as external |
| oxen-libquic, oxen-encoding, oxen-logging | `external/` | pinned by upstream at 50054886 | **Do not update.** The server daemon is built from the same pins; protocol and API must match. |

"Modern libraries" for this project therefore means: current third-party crypto/transport/format libraries, with the Oxen libraries held at the versions upstream Lokinet was written against.

## Task 1.8: gnutls without IDN (finding E9, optional)

- In libquic's `StaticBuild.cmake` gnutls rule: add `--without-idn` (and confirm `--without-p11-kit`, `--disable-tools`, `--disable-doc`, `--disable-tests`, `--without-brotli`, `--without-zstd`, `--without-zlib` are present or add them).
- Remove `libidn2_external`, `libunistring_external`, `libiconv_external` from gnutls's `DEPENDS`, and remove their `build_external` rules, version variables, and `utils/build_scripts/libidn2-no-tools.patch`.
- Verify gnutls's `configure` does not then try to use a bundled libunistring that fails to cross-compile; if it does, add `--with-included-unistring`.
- Keep the change only if host probe and one Android ABI build pass. Record the size and build-time difference.

## Task 1.9: Android build scripts

`contrib/android-configure.sh`:
- NDK selection: accept `NDK`; otherwise read the pinned version from a new one-line file `contrib/ndk-version` (initially `30.0.15729638`) and look for it under `$ANDROID_HOME/ndk`, `$ANDROID_SDK_ROOT/ndk`, `~/Android/Sdk/ndk`. If the pinned version is absent, fail with a message naming the version and the `sdkmanager` command to install it. Document NDK r28 (LTS) as the fallback in a comment.
- `ANDROID_API` default: 29, to match the app's `minSdk = 29` (`the app's build.gradle.kts:34`).
- ABIs default: `arm64-v8a armeabi-v7a x86_64` (the app's release build filters to the two ARM ABIs; `x86_64` is for the emulator).
- Add `-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON` for NDK r27; harmless on r28+, where 16 KB is the default.
- Build type: add `BUILD_TYPE` env (default `Release`); for `Debug` skip the strip step.
- Pass `-DLOCAL_MIRROR` (task 1.4) and `-DLOKINET_BUILD_TOOLS=ON`.
- Generated Makefile: after copying the `.so`, run the alignment check below; also copy `lokinet-probe` to `out/<abi>/`.

Alignment check (new `contrib/check-elf.sh <file>`): run `llvm-readelf -lW`, and fail unless every `LOAD` line's alignment column is `0x4000` or larger. Also print `NEEDED` entries and fail if anything other than `liblog.so`, `libc.so`, `libm.so`, `libdl.so` (and, after Phase 4, `libandroid.so` if used) appears.

`external/LOCAL-CHANGES.md` (new): one bullet per local modification inside `external/`, with file, what and why.

## Task 1.10: Release build flags (optional)

Try, measure, keep only what helps and passes the probe:
- `-DWITH_LTO=ON` (the option exists via `cmake/enable_lto.cmake`); expect a smaller, slightly faster library and a much longer link.
- `-Os` instead of `-O2` for `llarp` only (`CMAKE_CXX_FLAGS_RELEASE`).
- `-ffunction-sections -fdata-sections` so `--gc-sections` (already on the final link) is effective.

Record sizes per ABI before and after in the Log.

## Verification checklist
- [ ] `rm -rf build-android build-host && ./contrib/android.sh` builds all three ABIs with the pinned NDK.
- [ ] No occurrence of `CMAKE_POLICY_VERSION_MINIMUM` in `contrib/` (or exactly one, commented, for zstd).
- [ ] `grep -rn "linux-x86_64" cmake external/oxen-libquic/cmake contrib` returns nothing.
- [ ] `grep -n "UNBOUND\|SQLITE\|ZMQ\|EXPAT\|ZLIB" cmake/StaticBuild.cmake` returns nothing.
- [ ] Second clean build with the network disabled (`unshare -n` or airplane mode) succeeds using `deps-cache/`.
- [ ] `contrib/check-elf.sh` passes for every ABI.
- [ ] `contrib/host.sh release` and `asan` build; `lokinet-probe connect` still connects (if the testnet is usable) and `tunnel-loopback-test` output is unchanged from the Phase 0 baseline.
- [ ] `contrib/make-patches.sh` still reports no differences (this phase must not have changed protocol code).
- [ ] `external/LOCAL-CHANGES.md` lists every edit under `external/`.
- [ ] `the app's helper install script` still works unchanged.

## Exit criteria
All boxes ticked; dependency table in the Log filled with old → new versions and any that were held back.

## Risks and fallbacks
- A newer gnutls or ngtcp2 breaks libquic: hold that dependency at the current version. The current set is recent enough.
- NDK r30 is a recent release and may have toolchain bugs: fall back to r28 LTS by changing `contrib/ndk-version`.
- Removing options breaks a `CMake` reference somewhere: configure errors are immediate and name the variable; fix forward.

## Log
(dated notes go here)
