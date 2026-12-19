# Phase 4: Android runtime behaviour

## Goal
Inside a long-lived Android app process the library:
- logs to logcat or a callback;
- keeps its state in the directory the app gives it;
- starts fast after the first run;
- recovers from network changes;
- reports status;
- supports two contexts in one process.

## Prerequisites
Phase 3. An emulator or device with `adb`.

## Tasks

### 4.0 Run on Android as is
Push `lokinet-probe` and `liblokinet.so` to `/data/local/tmp/lokinet/` and run `connect` with `LD_LIBRARY_PATH=/data/local/tmp/lokinet`. Helper: `contrib/android-run.sh <abi> -- <args>`. Record whether it starts, how long ready takes, and any crash (`adb logcat -b crash`).

### 4.1 Logging (G6)
- `lokinet_set_logger(func, ctx)` and `lokinet_set_syncing_logger` exist (`lokinet_misc.h`). Check that they work on Android with `c++_static`.
- Add an Android logcat mode: `lokinet_log_to_system(int enable)` adds the spdlog Android sink (tag `lokinet`) when built for Android.
- Replace the `std::cout`/`std::cerr` writes in `lokinet_shared.cpp` (`:557` and `:693`) with `llarp::LogError`.
- Document the privacy note: at `debug`, logs contain addresses.

### 4.2 Data directory and warm start (G4, G5)
`Config::EmbeddedConfig()` (`config.cpp:1646`) persists nothing.

- **New function** `int lokinet_set_data_dir(const char* path, struct lokinet_context*)`, callable before `lokinet_context_start`:
  - Creates the directory if needed (fail with `-1` if not writable).
  - Sets the router data directory.
  - Enables the node database on disk (`nodedb/` under it, like the daemon).
  - Keeps profiles off.
  - Without it, behaviour is unchanged: in memory only.
- **Find the relevant code** by checking how the daemon config enables the on-disk nodedb (`[router] data-dir`, `NodeDB` constructor and `LoadFromDisk`) and why embedded doesn't (probably `data_dir` empty → in-memory). Implement the smallest change.
- **Measure** cold vs warm start on host, 5 runs each. Target warm start under 20 s. If not reached, check whether path-build timeouts dominate (G5) and whether known-good relays could be preferred (profiles: try enabling `m_saveProfiles` in the data-dir mode and measure again).
- **Check expiry:** stored RCs older than the network's expiry are dropped on load.

### 4.3 Persistent identity (needed for tests and the server-like `serve` mode)
- **New function** `int lokinet_set_keyfile(const char* path, struct lokinet_context*)`: if the file exists, load it; otherwise generate and save it. This maps to `[network] keyfile`.
- **App usage:** the app keeps an **ephemeral** identity (no keyfile). This function exists for the test server and `pair-test.sh`, so its address is stable across restarts.

### 4.4 Bootstrap
- **Built-in bootstrap:** `contrib/bootstrap/mainnet.signed` is compiled in. The gate showed "Loaded 4 bootstrap routers".
  - Check the RC expiry handling. If the built-in RCs expire, does start-up still work through the stored node database, or does the app need fresh bootstrap data? Record the result.
  - `lokinet_add_bootstrap_rc` exists for supplying fresh data.
- **Document** where to get a current `bootstrap.signed`: upstream's bootstrap service URL in `contrib/bootstrap/readme.txt`, or the daemon's `lokinet-bootstrap` tool.

### 4.5 Network changes
- **Investigate** first:
  - What 0.9 does when the default network changes. The link layer is `llarp/iwp/`, over libuv UDP.
  - Does `iwp` survive an address change (session keyed by remote endpoint)?
  - How long until links time out?
- **Add** `void lokinet_network_changed(struct lokinet_context*)`:
  - On the loop, close all link sessions (there are `router->linkManager()` methods to close links).
  - Mark paths for rebuild.
  - Start reconnecting at once.
  - Debounce repeated calls within 2 s.
- **Test:** host with a route switch, and a device switching Wi-Fi ↔ mobile. Measure time back to ready, and check that an open stream tunnel port still works afterwards (Phase 3.3).

### 4.6 Status and locking (G7)
- **`lokinet_status`** already returns 0 / -1 / -2 / -3. Add `lokinet_status_info(struct lokinet_status_info*, ctx)` with: known routers, connected routers, established paths, ready flag, uptime, own address.
- **`lokinet_wait_for_ready`** (G7): wait on a condition or poll without holding the context mutex.

### 4.7 Lifecycle and two contexts
- Start and stop 20 times in one process; no leak (ASan) and no hang.
- Free a context during start.
- Run two contexts at the same time:
  - check process-wide state: the netid (`lokinet_set_netid` is global), the logger, libuv default loop use, and statics in `llarp/`;
  - check that each context binds its own link port (no fixed port).
- Check threads (named) and that no signal handlers are installed. `lokinet_context_start` has `#ifdef SIG_PIPE signal(SIG_PIPE, SIGIGN)`, which is a typo and therefore dead code; remove it, since the app manages signals.

### 4.8 Idle behaviour and Doze
- On a device with the screen off, run `hold 3600`. Measure CPU time and data use per hour.
- If too high, find the tick and keep-alive intervals and expose them.
- Make `lokinet_network_changed` also usable as "resumed after a long pause".

## Verification checklist
- [ ] Probe runs on the emulator and a device
- [ ] Logcat output works
- [ ] Data dir: warm start measured, under 20 s or decision taken
- [ ] Keyfile gives a stable address across restarts
- [ ] Network change: back to ready, and the tunnel port still works
- [ ] `status_info` works
- [ ] `wait_for_ready` no longer blocks other calls
- [ ] 20 start/stop cycles clean under ASan
- [ ] Two contexts connect side by side
- [ ] Idle CPU and data measured

## Log
