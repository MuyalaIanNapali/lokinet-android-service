# Phase 1: Build system and toolchain

## Goal
`./contrib/android.sh` builds `liblokinet.so` (the embedded C API, not the VPN JNI library) for `arm64-v8a`, `armeabi-v7a` and `x86_64`. Builds are reproducible, use current dependencies, need no host shims, and a second clean build works offline.

## Prerequisites
Phase 0 (re-stripped tree, `host.sh`, probe, `pair-test.sh`).

## Out of scope
Behaviour changes in `llarp/`. Exception: compile fixes needed for the newer toolchain or dependencies. Keep them minimal; they also go into the server patch.

## Tasks

### 1.1 Android build of the embedded library
Rewrite `contrib/android-configure.sh`. The reference version builds the VPN JNI target `lokinet-android` with `BUILD_LIBLOKINET=OFF`.

- **CMake flags.** Set `-DBUILD_LIBLOKINET=ON -DBUILD_DAEMON=OFF -DWITH_BOOTSTRAP=OFF -DWITH_PEERSTATS=OFF -DBUILD_PACKAGE=OFF`, plus the reference's `FORCE_*_SUBMODULE`, `STATIC_LINK`, `BUILD_STATIC_DEPS` and `ANDROID_STL=c++_static`.
- **Target and output.** The build target is `lokinet-shared`; it produces `llarp/liblokinet.so`. Copy it to `out/<abi>/liblokinet.so` and the public headers to `out/include/`.
- **NDK selection.** Use `NDK` if set. Otherwise read the pinned version from `contrib/ndk-version` and look for it under `$ANDROID_HOME/ndk`, `$ANDROID_SDK_ROOT/ndk`, `~/Android/Sdk/ndk`.
  - First try r30 (`30.0.15729638`).
  - If 0.9.16 doesn't compile with r30, make the code fixes if they are few and local; fmt, ciso646 and `std::` removals are expected.
  - If the fixes are large, pin r26.3 (`26.3.11579264`, installed). Record the reason.
- **API level.** `ANDROID_API` defaults to 29 (the app's `minSdk`). The reference used 23.
- **Remove the JNI VPN wrapper.** `jni/` (`lokinet-android`) is not used. Remove `add_subdirectory(jni)` from the top-level `CMakeLists.txt` if Phase 0 kept the directory.
- **Remove the private `ifaddrs`.** Delete `llarp/android/ifaddrs.c`/`.h` and the `ANDROID_PLATFORM_SRC` line if the build allows it; bionic has had `getifaddrs` since API 24.
- **Check the result** with `contrib/check-elf.sh`:
  - every LOAD segment is aligned to at least `0x4000` (16 KB pages);
  - `NEEDED` lists only `liblog.so`, `libc.so`, `libm.so`, `libdl.so`;
  - the dynamic symbols include the `lokinet_*` C API.
  - Add `-Wl,-z,max-page-size=16384` to the shared library link if alignment is not already right.
- **Strip** the copied `.so`; keep the unstripped one as `out/<abi>/liblokinet.so.debug`.

### 1.2 Remove the host workarounds (H2, H3)
- **H2:** in `cmake/StaticBuild.cmake`, pass `DOWNLOAD_EXTRACT_TIMESTAMP ON` (true = keep the timestamps stored in the archive) to every `ExternalProject_Add` (in `build_external`). That keeps archive timestamps, so autotools doesn't try to regenerate files. Then delete the `aclocal`/`automake`/`yacc`/`flex` shims and confirm the host build passes without them.
- **H3:** in `llarp/CMakeLists.txt`, only link libcrypt if it is usable in the target being built: skip it when `BUILD_LIBLOKINET` is on and `STATIC_LINK` is on, or test that it is PIC. Simplest is a new option `WITH_LIBCRYPT` (default `ON` for the daemon, forced `OFF` here). Delete the pkg-config wrapper.

### 1.3 Download robustness (H1)
- **zlib:** use `https://github.com/madler/zlib/releases/download/v${ZLIB_VERSION}` as the primary mirror and `https://zlib.net` as the second (the newest version is on both).
- **Offline cache:** add `deps-cache/` and `contrib/fetch-deps.sh`, which downloads every `*_SOURCE` into it with hash checks. Pass `-DLOCAL_MIRROR=file://…/deps-cache` from both build scripts.
- **Check:** a second clean build succeeds with the network disabled.

### 1.4 Trim the build to what the embedded library uses
- **List the dependencies actually linked** into `liblokinet.so` (from the link line).
- **Expected in use:** libuv, libsodium, libzmq (oxenmq), unbound (+ OpenSSL, expat), zlib (OpenSSL/curl?), ngtcp2 (in-tree), oxenc, oxen-logging, fmt, spdlog, nlohmann, libntrup.
- **Remove from `StaticBuild.cmake`** whatever isn't linked: curl and cpr when `WITH_BOOTSTRAP=OFF`, sqlite when `WITH_PEERSTATS=OFF`. Keep version variables only for what is built.
- **Remove from the top-level `CMakeLists.txt`** options that can't take effect here: `USE_AVX2`, `USE_NETNS`, `EMBEDDED_CFG`, `WITH_HIVE`, `BUILD_PACKAGE`, `WITH_COVERAGE`, GUI options, installer and macOS includes, `CROSS_*`.
  - Edits to the top-level CMake files are not part of the server patch (the daemon uses the reference build files); list them in `progress.md`.

### 1.5 Dependency updates (H4)
Update each pinned dependency to its current stable release (look up the version and SHA on the project's own release page at the time). Do them one at a time. After each, run a host build, one Android ABI, and `pair-test.sh` (or at least `connect`).

| Dependency | Pinned | Notes |
|-----------|--------|-------|
| libsodium | 1.0.18 | → 1.0.20 or newer |
| libuv | 1.44.2 | → current 1.x; check the uvw submodule compiles against it (uvw tracks libuv versions; update uvw only if required, and then with care) |
| libzmq | 4.3.4 | → 4.3.5 |
| OpenSSL | 3.0.7 | → current 3.x LTS; used by unbound only |
| unbound | 1.17.0 | → current; it ships pre-generated parsers, so no yacc needed |
| expat | 2.5.0 | → current 2.x |
| zlib | 1.2.13 | → current (1.3.x) |
| sqlite, curl | — | removed in 1.4 if unused |
| fmt / spdlog / oxen-logging / oxenmq / oxenc | submodules | **Do not update** beyond what 0.9.16 pins: the server must match, and these are API-sensitive |
| ngtcp2 | submodule (old in-tree ngtcp2) | **Do not update**: the 0.9 QUIC tunnel code is written against this version, and the wire format must match the server |

Record old → new in `progress.md`.

### 1.6 Wrapper script for the app
Update `the app's helper install script`. It now copies `out/<abi>/liblokinet.so` (the old name was `liblokinet-android.so`) and `out/include/`. The JNI library from Phase 5 adds `liblokinet-jni.so`; see Phase 5.

## Verification checklist
- [ ] Clean `./contrib/android.sh` builds all three ABIs
- [ ] `check-elf.sh` passes for each
- [ ] Host build passes with no shims on `PATH` and no pkg-config wrapper
- [ ] Second clean build passes offline
- [ ] `pair-test.sh` on host gives the same result as the Phase 0 baseline (no regression)
- [ ] `make-patches.sh` output contains only intended compile fixes
- [ ] Dependency table in `progress.md`

## Risks and fallbacks
- An updated dependency breaks the old code (most likely libuv/uvw or OpenSSL/unbound): keep the old version and record it.
- The NDK r30 libc++ removed something 0.9 uses: fix in code if small, otherwise pin r26.

## Log
