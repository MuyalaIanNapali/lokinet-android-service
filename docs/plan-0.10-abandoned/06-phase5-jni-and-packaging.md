# Phase 5: JNI layer and packaging

## Goal
Kotlin code in the app can create, use and destroy Lokinet instances through a small, stable native interface, and `liblokinet-android.so` exports nothing but that interface.

## Prerequisites
- Phase 4: the C++ API has `Options`, `establish_tcp`, `establish_udp`, `close_tunnel`, `network_changed`, `status`, `stop_async`, and the static logging functions.

## Out of scope
- The Kotlin wrapper's higher-level design (`LokinetNode`, `LokinetBridge`, OkHttp integration, UDP relay). That is Phase 2 of the app plan. This phase defines the native contract and supplies a thin reference Kotlin file so the contract can be tested.

## Why the JNI code lives in this tree
The library is built with `ANDROID_STL=c++_static`, and the C++ API passes `std::string`, `std::function` and `std::shared_ptr` across the boundary. Any code using that API must be compiled against the same libc++ and linked into the same shared object. The app already ships other native libraries (`libmls.so`, `libspqr.so`, `libmedia_lib.so`), so a shared libc++ would risk clashes. One self-contained `.so` with a C (JNI) surface avoids all of that.

## Files
| Path | New/changed | What |
|------|-------------|------|
| `android/jni/lokinet_jni.cpp` | new | All JNI functions |
| `android/jni/jni_util.hpp` | new | Small helpers: env attach, string/array conversion, exception translation, global-ref wrapper |
| `android/lokinet_android.cpp` | deleted | Placeholder no longer needed |
| `android/CMakeLists.txt` | changed | Sources, visibility, exports |
| `android/exports.map` | new | Linker version script |
| `android/kotlin/com/example/app/lokinet/LokinetNative.kt` | new | Reference declarations of the `external` functions (copied or symlinked into the app module) |
| `android/README.md` | new | The contract: classes, signatures, threading, error codes |
| `contrib/android-configure.sh` | changed | Copy the Kotlin file to `out/kotlin/` |

Kotlin package: `com.example.app.lokinet` (the app's namespace is `com.example.app`, `the app's build.gradle.kts:22`). The class path is a single constant in `lokinet_jni.cpp` (`kClassName`) because registration uses `RegisterNatives`, so renaming the package later is a one-line change.

---

## Task 5.1: The Kotlin-facing contract

```kotlin
package com.example.app.lokinet

internal object LokinetNative {
    const val API_VERSION = 1

    init { System.loadLibrary("lokinet-android") }

    /** Must equal API_VERSION; checked by the wrapper at start-up. */
    @JvmStatic external fun nativeApiVersion(): Int
    @JvmStatic external fun nativeLibraryVersion(): String

    // ---- process-wide logging ----
    /** level: 0 trace … 5 critical, 6 off.  toLogcat: also write to logcat under tag "lokinet". */
    @JvmStatic external fun nativeSetLogging(levels: String, toLogcat: Boolean, sink: LogSink?)

    // ---- instance lifecycle ----
    /**
     * Starts an instance.  Returns an opaque handle (never 0) or throws LokinetException.
     * network: 0 = mainnet, 1 = testnet.
     * dataDir: absolute path; created if missing.
     * bootstrapRcs: signed RelayContact blobs, may be empty to use the built-in ones.
     * extraConfig: ini text, may be empty.
     */
    @JvmStatic external fun nativeCreate(
        network: Int, dataDir: String, bootstrapRcs: Array<ByteArray>, extraConfig: String,
        listener: Listener,
    ): Long

    /** Stops and frees the instance.  Returns immediately; listener.onStopped() is called when done. */
    @JvmStatic external fun nativeDestroy(handle: Long)

    // ---- tunnels ----
    /** protocol: 0 = TCP, 1 = UDP.  Result is delivered to cb exactly once. */
    @JvmStatic external fun nativeEstablish(
        handle: Long, protocol: Int, remote: String, remotePort: Int, cb: TunnelCallback,
    )
    @JvmStatic external fun nativeCloseTunnel(handle: Long, localPort: Int): Boolean

    // ---- misc ----
    @JvmStatic external fun nativeNetworkChanged(handle: Long)
    /** Returns a snapshot; see Status.  Blocks briefly (hops to the Lokinet thread). */
    @JvmStatic external fun nativeStatus(handle: Long): Status

    interface Listener {
        fun onConnected()
        fun onDisconnected()
        fun onStopped()
    }
    interface TunnelCallback {
        fun onEstablished(remote: String, remotePort: Int, localPort: Int, suggestedMtu: Int)
        fun onFailed(message: String)
    }
    fun interface LogSink { fun log(level: Int, category: String, message: String) }

    class Status(
        @JvmField val state: Int,            // 0 STARTING, 1 BOOTSTRAPPING, 2 CONNECTING, 3 CONNECTED, 4 STOPPING, 5 STOPPED
        @JvmField val knownRelays: Int,
        @JvmField val relayConnections: Int,
        @JvmField val outboundPaths: Int,
        @JvmField val sessions: Int,
        @JvmField val tcpTunnels: Int,
        @JvmField val udpTunnels: Int,
        @JvmField val localAddress: String,
        @JvmField val uptimeMs: Long,
    )
}

class LokinetException(message: String) : RuntimeException(message)
```

Threading rules (go into `android/README.md` verbatim):
- All `native*` functions may be called from any thread.
- `Listener`, `TunnelCallback` and `LogSink` methods are called on a native Lokinet thread. They must return quickly and must not call `nativeDestroy` or `nativeStatus` synchronously for the same instance from inside the callback (post to another thread instead).
- After `nativeDestroy(handle)` the handle is invalid immediately. Using it again throws `LokinetException("invalid handle")`; it never crashes.
- `onStopped` is the last callback for an instance.
- No callback is ever invoked after `onStopped`; a `TunnelCallback` that was still pending at destroy time receives `onFailed("stopped")` before `onStopped`.

## Task 5.2: `jni_util.hpp`

Helpers, all `inline`/header-only:
- `JavaVM* g_vm` set in `JNI_OnLoad`.
- `struct ScopedEnv`: gets a `JNIEnv*` for the current thread; if the thread is not attached, attaches it with `AttachCurrentThreadAsDaemon` and a thread name (`"lokinet"`), and registers a `pthread_key` destructor that detaches at thread exit. The Lokinet loop thread is long-lived, so it attaches once.
- `class GlobalRef`: RAII around `NewGlobalRef`/`DeleteGlobalRef`, movable; its destructor obtains an env through `ScopedEnv` (it can run on any thread).
- `std::string to_string(JNIEnv*, jstring)` (handles null → empty); `jstring to_jstring(JNIEnv*, std::string_view)`. For text that may not be valid modified UTF-8 (log messages, error strings containing arbitrary bytes), build the Java string through `new String(byte[], "UTF-8")` instead of `NewStringUTF` to avoid CheckJNI aborts.
- `std::string to_bytes(JNIEnv*, jbyteArray)`.
- `void throw_java(JNIEnv*, const char* msg)`: throws `LokinetException`.
- `template <class F> auto guarded(JNIEnv*, F&&, fallback)`: runs `F` in `try { } catch (const std::exception& e) { throw_java(env, e.what()); } catch (...) { throw_java(env, "unknown native error"); }` and returns `fallback`. **Every** JNI entry point body goes through this. No C++ exception may unwind into the JVM.
- `bool check_exception(JNIEnv*)`: after each upcall, `ExceptionCheck`; if set, `ExceptionDescribe` + `ExceptionClear` and log at `error`. A Java exception from a callback must never be left pending on a native thread.

Cached IDs (looked up once in `JNI_OnLoad`, stored as globals): classes `LokinetNative$Listener`, `$TunnelCallback`, `$LogSink`, `$Status`, `LokinetException` (as global refs) and their method IDs / the `Status` constructor ID. Class lookups must happen in `JNI_OnLoad` (called on a thread with the app class loader); `FindClass` from a native-attached thread would use the system class loader and fail.

## Task 5.3: Handle table

Raw pointers as `jlong` handles crash on misuse. Use a registry:

```cpp
struct Instance {
    std::unique_ptr<lokinet::Lokinet> net;
    GlobalRef listener;
    std::atomic<bool> stopping{false};
};
std::mutex g_mutex;
std::unordered_map<jlong, std::shared_ptr<Instance>> g_instances;
jlong g_next_handle = 1;

std::shared_ptr<Instance> lookup(jlong h);   // throws std::invalid_argument("invalid handle")
```
Every call copies the `shared_ptr` under the mutex and works on the copy, so a concurrent destroy can't free the instance mid-call.

## Task 5.4: `lokinet_jni.cpp` functions

`JNI_OnLoad(JavaVM*, void*)`: store the VM; cache classes and IDs; `RegisterNatives` on `kClassName` with the table below; return `JNI_VERSION_1_6`. If anything fails, log to logcat with `__android_log_print` and return `JNI_ERR`.

| Kotlin | JNI signature | Native behaviour |
|--------|---------------|------------------|
| `nativeApiVersion` | `()I` | returns `1` |
| `nativeLibraryVersion` | `()Ljava/lang/String;` | `llarp::LOKINET_VERSION_FULL` or equivalent from `constants/version.hpp` |
| `nativeSetLogging` | `(Ljava/lang/String;ZLcom/example/app/lokinet/LokinetNative$LogSink;)V` | `Lokinet::set_log_level`, `log_to_system`, and `set_log_callback` with a lambda holding a `GlobalRef` to the sink; null sink removes the callback |
| `nativeCreate` | `(ILjava/lang/String;[[BLjava/lang/String;Lcom/example/app/lokinet/LokinetNative$Listener;)J` | Build `lokinet::Options`; construct `Lokinet`; register persistent `on_connected`/`on_disconnected` callbacks that upcall the listener; insert into the table; return the handle. Construction errors become `LokinetException`. |
| `nativeDestroy` | `(J)V` | Remove from the table; set `stopping`; start a detached `std::thread` that destroys the `Lokinet` (blocking stop + wait happens there), then upcalls `onStopped`, then releases the listener ref. Unknown handle: no-op. |
| `nativeEstablish` | `(JILjava/lang/String;ILcom/example/app/lokinet/LokinetNative$TunnelCallback;)V` | Validate port 1–65535 and protocol; `GlobalRef` the callback inside a `shared_ptr`; call `establish_tcp` or `establish_udp` with lambdas that upcall `onEstablished` / `onFailed` |
| `nativeCloseTunnel` | `(JI)Z` | `close_tunnel` |
| `nativeNetworkChanged` | `(J)V` | `network_changed` |
| `nativeStatus` | `(J)Lcom/example/app/lokinet/LokinetNative$Status;` | `status()`, then `NewObject` with the cached constructor |

Upcall pattern (all callbacks):
```cpp
ScopedEnv env;
if (!env) return;
env->CallVoidMethod(ref.get(), methodId, args…);
check_exception(env);
// delete local refs created for args (strings) explicitly: these threads never return to Java,
// so local references would otherwise accumulate.
```
Use `PushLocalFrame(8)` / `PopLocalFrame(nullptr)` around each upcall to make the local-reference cleanup automatic.

Callbacks after destroy: the on-connected/disconnected lambdas capture a `std::weak_ptr<Instance>` and check `stopping` before upcalling. Tunnel callbacks capture the callback's own `GlobalRef`, so they remain valid; pending ones are failed by the core at shutdown (Phase 4 shutdown order).

Logging callback rate: at `trace` the sink can receive thousands of messages per second, each an upcall. Apply the level filter natively before the upcall (already done by spdlog levels) and document that the `LogSink` is meant for `info` and above.

## Task 5.5: Build, visibility and exports (finding D2)

`android/CMakeLists.txt`:
```cmake
add_library(lokinet-android SHARED jni/lokinet_jni.cpp)
target_link_libraries(lokinet-android PRIVATE liblokinet lokinet-base-internal log)
target_compile_options(lokinet-android PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
target_link_options(lokinet-android PRIVATE
  -Wl,--no-undefined
  -Wl,--gc-sections
  -Wl,--exclude-libs,ALL
  -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map
  -Wl,-z,max-page-size=16384)
set_target_properties(lokinet-android PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/exports.map)
```
`android/exports.map`:
```
{
  global: JNI_OnLoad; JNI_OnUnload;
  local: *;
};
```
- Remove `--whole-archive`: with `RegisterNatives`, everything needed is reachable from `JNI_OnLoad`, and `--gc-sections` drops the rest.
- `--exclude-libs,ALL` hides symbols from all static archives (gnutls, libevent, sodium…), which prevents clashes with other native libraries in the app that might bundle their own copies.
- To make `--gc-sections` effective, compile `llarp` with `-ffunction-sections -fdata-sections` (Phase 1 task 1.10; add here if skipped).
- Keep stripping in the generated Makefile; additionally keep the unstripped library as `out/<abi>/liblokinet-android.so.debug` (or a `symbols/` folder) for symbolising native crashes with `ndk-stack`.

`contrib/check-elf.sh` (from Phase 1) gains a check: `llvm-nm -D --defined-only` lists exactly `JNI_OnLoad` (and `JNI_OnUnload` if implemented).

Expected result: a smaller library than today's 8–10 MB; record sizes.

## Task 5.6: App integration points (reference only)

No change to `the app's helper install script` is required: it copies `build-android/out/<abi>/liblokinet-android.so` into `app/src/main/jniLibs/<abi>/`. Two small additions for the app side to note in `android/README.md`:
- Copy `out/kotlin/com/example/app/lokinet/LokinetNative.kt` into the app's `client/lokinet` module (or keep one source of truth here and have the build script copy it).
- ProGuard/R8 keep rules (the native side looks these up by name):
  ```
  -keep class com.example.app.lokinet.LokinetNative { *; }
  -keep class com.example.app.lokinet.LokinetNative$* { *; }
  -keep class com.example.app.lokinet.LokinetException { *; }
  ```
- Packaging: the app's release build uses `abiFilters` arm64-v8a and armeabi-v7a (`app/build.gradle.kts:59`); there is also an `x86` folder in `jniLibs` for which no Lokinet build exists. Either add `x86` to the Lokinet ABI list (libquic's `StaticBuild.cmake` has an `x86` branch) or make sure the app never loads Lokinet on 32-bit x86 emulators. Recommend: don't build `x86`; document it.
- `android:extractNativeLibs`: with 16 KB aligned, uncompressed libraries the default (no extraction) works.
- Permissions: only `android.permission.INTERNET` (the app has it).

## Task 5.7: Tests

1. **Host JNI smoke test (optional but cheap):** build `lokinet_jni.cpp` for the host JVM (`find_package(JNI)`) as `liblokinet-android.so` and run a 30-line Java `main` that loads it, sets logging, creates an instance, prints status, destroys it. Catches signature mistakes without a device.
2. **Instrumented test in the app** (`the app's instrumented test`), run on the emulator and one device:
   - `apiVersionMatches`
   - `createAndDestroy`: create with a temp dir under `noBackupFilesDir`; wait for `onStopped` within 15 s.
   - `reachesConnected`: `onConnected` within 120 s (skipped with a clear message if the testnet is down; uses `Assume`).
   - `statusFields`: local address ends with `.loki`.
   - `tcpTunnel` and `udpTunnel`: against the test daemon from Phase 6 (address from an instrumentation argument; skipped if absent).
   - `invalidHandle`: calls after destroy throw `LokinetException`.
   - `callbackExceptionDoesNotCrash`: a listener that throws from `onConnected`; process survives.
   - `twoInstances`.
   - `destroyWhileEstablishing`: destroy 100 ms after `nativeEstablish`; callback gets `onFailed`, then `onStopped`.
   - `stress`: 20 create/destroy cycles.
3. **CheckJNI:** run the suite with `adb shell setprop debug.checkjni 1` (emulators have it on by default); no warnings in logcat.
4. **Leak check:** during `stress`, global reference count from `adb shell dumpsys meminfo <pkg>` (or `Debug.getNativeHeapAllocatedSize`) returns to within a small margin of baseline.

## Verification checklist
- [ ] All three ABIs build with warnings as errors.
- [ ] `contrib/check-elf.sh`: only `JNI_OnLoad`/`JNI_OnUnload` exported; 16 KB aligned; only system libraries in `NEEDED`.
- [ ] Library sizes recorded (before/after).
- [ ] Host JNI smoke test passes (if built).
- [ ] Instrumented tests pass on the x86_64 emulator and on one arm64 device.
- [ ] No CheckJNI warnings.
- [ ] A forced native crash (debug-only test hook) symbolises with `ndk-stack` and the kept debug library.
- [ ] `android/README.md` documents signatures, threading rules, keep rules, bootstrap format, logging privacy note.
- [ ] `the app's helper install script` output loads in the app.

## Exit criteria
All boxes ticked.

## Risks and fallbacks
| Risk | Fallback |
|------|----------|
| `--exclude-libs,ALL` or the version script removes something needed at run time (for example symbols looked up dynamically) | There are none expected (no `dlsym`); if a load error appears, add the specific symbol to `exports.map` |
| Without `--whole-archive`, static initialisers in unreferenced objects are dropped (for example log category registration) | They are only side-effect registrations of categories that are then never used; if something is missing, reference it explicitly from `lokinet_jni.cpp` |
| Thread attach/detach mistakes cause a crash at thread exit | Use the `pthread_key` destructor pattern exactly; covered by the stress test |
| Another native library in the app also contains libevent or libsodium with default visibility | Our copies are hidden; theirs don't affect us |

## Log
(dated notes go here)
