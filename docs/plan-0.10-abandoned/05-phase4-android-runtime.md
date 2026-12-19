# Phase 4: Android runtime behaviour of the embedded client

## Goal
The library behaves correctly inside a long-lived Android app process: it logs to logcat, keeps its files where the app says, starts from bootstrap data the app supplies, recovers quickly from network changes, reports its state, and starts and stops cleanly, including two instances side by side.

## Prerequisites
- Phase 3 (tunnels and `TunnelManager`).
- An emulator or device with `adb` (x86_64 emulator image, API 29 or newer, with Google APIs not required).
- `lokinet-probe` built for Android (Phase 0/1 put it in `build-android/out/<abi>/`).

## Out of scope
- JNI (Phase 5). Everything here is tested with the native `lokinet-probe` executable pushed over adb, so problems are found before Java is involved.
- App-side lifecycle (foreground service, connectivity callbacks); the app plan owns that.

## Files touched
`include/lokinet.hpp`, `llarp/lokinet.cpp`, `llarp/router/router.{hpp,cpp}`, `llarp/link/endpoint.{hpp,cpp}`, `llarp/config/config.{hpp,cpp}`, `llarp/nodedb.{hpp,cpp}`, `llarp/contact/relay_contact.hpp`, `CMakeLists.txt`, `tools/lokinet-probe.cpp`, `contrib/android-run.sh` (new).

---

## Task 4.0: Run on Android at all

Before changing anything, find out what happens today.

New helper `contrib/android-run.sh <abi> -- <probe args>`:
1. `adb push build-android/out/<abi>/lokinet-probe /data/local/tmp/`
2. `adb shell mkdir -p /data/local/tmp/lokinet-data`
3. `adb shell /data/local/tmp/lokinet-probe --data-dir /data/local/tmp/lokinet-data "$@"`

Run `connect --log-level debug`. Record in the Log: does it start, bind, bootstrap, connect; any crash (collect the tombstone with `adb logcat -b crash`). Limits of this method: the shell user has different SELinux rules and network permissions from an app, so a pass here is necessary but not sufficient; Phase 5 repeats the check inside an app process.

## Task 4.1: Logging (finding C4)

Current behaviour: for an embedded config, `[logging] type` defaults to `none` (`config.cpp:1304–1311`), meaning Lokinet does not touch the logging system; `Router::init_logging` (`router.cpp:309–355`) only adds a sink when a type is set. `oxen::log::add_sink(spdlog::sink_ptr, pattern)` exists (`oxen/log.hpp:334`).

Changes:
1. Public API in `lokinet.hpp`, static functions, callable before constructing an instance:
   ```cpp
   enum class LogLevel { trace, debug, info, warn, error, critical, off };
   using log_callback = std::function<void(LogLevel level, std::string_view category, std::string_view message)>;

   /// Routes Lokinet log output.  Process-wide.  Call once, before creating instances.
   static void set_log_callback(log_callback cb);          // nullptr removes it
   static void set_log_level(std::string_view levels);     // same syntax as [logging] level, e.g. "*=info,session=debug"
   static void log_to_system(bool enable = true);          // Android: logcat with tag "lokinet"; elsewhere: stderr
   ```
2. Implementation in `lokinet.cpp`:
   - `log_to_system`: on Android add `spdlog::sinks::android_sink_mt("lokinet")` (header `spdlog/sinks/android_sink.h`, needs `liblog`, already linked) via `oxen::log::add_sink`; on other platforms a stderr sink. Keep a static flag so it is added once.
   - `set_log_callback`: a small `spdlog::sinks::base_sink<std::mutex>` subclass that forwards `msg.level`, `msg.logger_name`, `msg.payload` to the callback. The callback runs on whichever thread logged; document that it must be fast and thread-safe.
   - `set_log_level`: `oxen::log::extract_categories(levels).apply(...)` as `init_logging` does.
3. Leave the config default `none` as is, so the app controls logging through these functions and two instances don't fight over the global logger.
4. Pattern for logcat: no timestamp or level (logcat adds them): `"[%n] %v"`.

Privacy note for the README: at `debug` and `trace`, logs contain remote addresses and ports. The app's release build must use `warn` or the callback with its own filtering.

## Task 4.2: Data directory (findings B5, C5)

Current behaviour: `Lokinet(std::string config)` creates `llarp::Config{EmbeddedClient, ini}` with an empty data directory, which becomes `.` (`config.cpp:133`). Files written under the data directory: `nodedb/` (`nodedb.cpp:514`), `profiles.dat` if `save-profiles` is on (`router.cpp:889`; default off for embedded, `config.cpp:400–405`), a default bootstrap file if present (`nodedb.cpp:580`), and the key file if configured.

Changes:
1. New options struct and constructor in `lokinet.hpp` (keeps the existing constructors):
   ```cpp
   struct Options
   {
       Network network = Network::TESTNET;
       std::filesystem::path data_dir;            // required; created if missing
       std::vector<std::string> bootstrap_rcs;    // raw signed RelayContact bytes, see 4.4
       std::string extra_config;                  // ini text merged over the defaults
       std::optional<std::filesystem::path> keyfile;   // unset = ephemeral identity
   };
   explicit Lokinet(Options opts, std::shared_ptr<oxen::quic::Loop> loop = nullptr);
   ```
2. In the constructor: `std::filesystem::create_directories(opts.data_dir)`; fail with a clear exception if it can't be created or isn't writable (try creating and removing a temp file). Use `llarp::Config{EmbeddedClient, ini, data_dir}` (the three-argument constructor exists, `config.cpp:1670`).
3. Audit for writes outside the data directory: `grep -rn "current_path\|tmpnam\|/tmp\|getenv(\"HOME\|temp_directory_path" llarp` over compiled files. Fix or record each.
4. NodeDB persistence: confirm what an embedded client writes and reads on restart (the `disk_loop`, `router.hpp:143–145`). Persisted RCs make the second start much faster; verify they are used and that stale/expired entries are purged (`nodedb.cpp:258`).
5. Document: the app should pass `context.noBackupFilesDir/lokinet` so nothing is included in cloud backups.

## Task 4.3: Listen port for embedded clients (finding C1)

`router.cpp:466–471`:
```cpp
_listen_address = _config.links.listen_addr.value_or(DEFAULT_CLIENT_ADDR);   // 0.0.0.0:1091
if (_config.links.listen_addr && embedded())
    _listen_address.set_port(0);
```
The comment says embedded should use port 0, but that only happens when an address was configured. Change to: for embedded, if no address is configured use `0.0.0.0:0`; if one is configured, respect it including its port.

```cpp
if (embedded() && !_config.links.listen_addr)
    _listen_address = quic::Address{"0.0.0.0", 0};
```
Check that nothing later relies on `_listen_address.port()` being non-zero for a client (search `listen_addr()` users in `link/endpoint.cpp`); the bound port can be read back from `endpoint->local()` if needed.

This goes into the server patch too; it only affects embedded instances.

## Task 4.4: Bootstrap data (findings C2, C3)

Current behaviour: bootstrap RCs come from files listed in `[bootstrap] add-node` (must exist, `config.cpp:1276–1292`), else `<data-dir>/<default_bootstrap>` if it exists (`nodedb.cpp:580–590`), else the compiled-in fallback for the network ID (`nodedb-bootstraps.cpp.in`, generated by `llarp/CMakeLists.txt:187–196` from the two `LOKINET_BOOTSTRAP_FALLBACK_*` cache paths).

Changes:
1. In-memory bootstraps: add `std::vector<std::string> BootstrapConfig::rcs` (raw bytes) and have `NodeDB::load_bootstraps` parse those first, with the same parse/verify function it uses for the compiled-in fallbacks. `Options::bootstrap_rcs` fills this vector directly (not through ini text, since the data is binary).
2. Stop compiling in the 0.9 mainnet file: in `CMakeLists.txt` set the default of `LOKINET_BOOTSTRAP_FALLBACK_MAINNET` to an empty string and delete `contrib/bootstrap/mainnet.signed`. The `foreach` in `llarp/CMakeLists.txt` already skips empty values.
3. Clear error: in `NodeDB` start-up, if there are no bootstraps at all and no stored RCs, throw `std::runtime_error{"no bootstrap relays available for network '<id>'"}` instead of the current warning (`nodedb.cpp:449–452`) followed by never connecting. Make sure the exception propagates out of the `Lokinet` constructor.
4. Verify what happens with an **expired** RC in the bootstrap list (the testnet one is from 2025-06-30): is it rejected, or used for the initial connection anyway? Read the bootstrap RC load path and write the answer into `README.md` under "Bootstrap". If expired RCs are rejected, the app will need a fresh signed RC and this becomes a decision point.
5. Document the format so the app can ship an updated file: a bt-encoded list of signed RelayContacts, the same bytes as `contrib/bootstrap/testnet.signed`.

## Task 4.5: Network changes (findings B4, D5)

Problem: the link endpoint is one UDP socket bound to `0.0.0.0` (`link/endpoint.cpp:84–98`). When Android switches from Wi-Fi to mobile, the socket stays valid, but the relay connections' peers now see a different source address. Without help, the client notices only when the 63 s idle timeout (`CLIENT_IDLE_TIMEOUT`, `link_manager.hpp:50`) or path pings fail.

Investigation first (half a day, results into the Log):
- Does the pinned libquic/ngtcp2 configuration allow QUIC connection migration (the relay keeps the connection when the client's address changes)? Test on host: start `lokinet-probe hold`, then change the default route (two network namespaces, or switch between Ethernet and Wi-Fi), and watch whether relay connections survive.
- What does the path layer do when a relay connection closes (`link::Endpoint::on_conn_closed`, `endpoint.hpp:294`) and how fast do paths rebuild?

Design (works regardless of the migration answer):

Public API:
```cpp
/// Tell Lokinet the device's network changed (new default network, or connectivity regained).
/// Safe from any thread; calls within 2 s of each other are coalesced.
void network_changed();
```

`Router::network_changed()` (new, runs on the loop, debounced with a 2 s one-shot timer):
1. Log at `info`.
2. If migration works: send a path-validating packet on each relay connection (a ping through the control stream) and give each connection 3 s to answer; close the ones that don't.
3. If migration doesn't work: `link_endpoint().close_all…` for all relay connections quietly (use the existing `relay_conn::close_all_quietly`, `endpoint.hpp:68`), then let the normal tick logic reconnect: call `link_manager().connect_to_keep_alive(n)` (`link_manager.hpp:116`) immediately rather than waiting for the next tick.
4. Mark outbound paths of all sessions for rebuild (`invalidate_paths()` on outbound sessions, as `OutboundClientSession::recv_close` does, `session.cpp` near line 830), so new paths are built over the new connections.
5. Fire `_on_disconnected` callbacks if `_is_connected` was true, and `_on_connected` again when connectivity returns, through the existing mechanism (`router.cpp:992` `process_on_conn_callbacks`).

Tunnels: local TCP listeners and UDP sockets are owned by `TunnelManager` (Phase 3) and are unaffected. In-flight TCP connections are closed with `TUNNEL_SHUTDOWN` when their session's tunnel resets; OkHttp retries; the WebSocket reconnects.

Also handle "no network": if the app calls `network_changed()` while offline, connects fail quickly; ensure the reconnect loop backs off (check `connect_to_keep_alive` and the bootstrap retry counter `_bootstrap_fails`, `nodedb.cpp:469–480`) rather than spinning. Target: no more than one attempt per 5 s while offline.

## Task 4.6: Status (finding B3)

Public API:
```cpp
enum class State { STARTING, BOOTSTRAPPING, CONNECTING, CONNECTED, STOPPING, STOPPED };

struct Status
{
    State state;
    int known_relays;          // NodeDB::num_rcs()
    int relay_connections;     // link::Endpoint::num_relay_conns()
    int outbound_paths;        // established outbound paths across sessions
    int sessions;              // established sessions
    int tcp_tunnels, udp_tunnels;
    std::string local_address; // "<pubkey>.loki" of this instance
    std::chrono::milliseconds uptime;
};

Status status() const;                 // safe from any thread (loop.call_get)
std::string local_address() const;
```
State mapping: `STARTING` until the router is running; `BOOTSTRAPPING` while `NodeDB` reports bootstrap in progress (`_bootstrap_running`); `CONNECTING` until `Router::_is_connected`; `CONNECTED` when true; `STOPPING`/`STOPPED` from `Context::is_stopping()` / after `wait()`.

Use `Router::id()` (`router.hpp:265`) formatted as a `NetworkAddress` for `local_address`.

## Task 4.7: Lifecycle and multiple instances (findings B9, C7)

1. **Stop without blocking the caller.** Add `void stop_async(std::function<void()> on_stopped)` and keep the destructor blocking (RAII) but document it. JNI (Phase 5) will call `stop_async` and destroy the object from a background thread.
2. **Shutdown order.** Verify and, where needed, enforce: tunnels closed (`TunnelManager::close_all`) → sessions closed (send `session_close`) → link endpoint shut down → loop stopped → `disk_loop` drained. Test: 50 start/stop cycles on host under ASan with no leak report and no hang (10 s watchdog per cycle).
3. **Stop during start.** Destroying the instance while it is still bootstrapping must not hang; `NodeDB::bootstrap` checks for router stop (`nodedb.cpp:154`), verify with a test that stops 500 ms after construction.
4. **Two instances.** The app wants one instance for account traffic and one for anonymous traffic. Audit process-wide state:
   - `RelayContact::BLOCK_BOGONS` (`relay_contact.hpp:45`), set from config at `router.cpp:475`: make it an instance value read from the router's config, or document that both instances must use the same setting (simplest: leave static, assert equal in debug).
   - `path::next_path_log_id` (`path.hpp:226`): only a log counter, but make it `std::atomic` since two loops increment it.
   - Logging: global by design (4.1).
   - libsodium `sodium_init()`: idempotent.
   - libevent thread support `evthread_use_pthreads()` (libquic `loop.cpp:138`): idempotent.
   - `log::Cat` statics: fine.
   - Search for others: `grep -rnE "^\s*(inline )?static [^(]*;|^\s*static [^(]*=" llarp --include=*.hpp --include=*.cpp` and review non-const hits in compiled files.
   - With task 4.3, both instances bind distinct UDP ports.
   Test: `lokinet-probe --instances 2 connect` (add the option): both reach connected; each reports a different `local_address`.
5. **Threads.** Count threads of a running instance (`ls /proc/<pid>/task | wc -l`): expect the main loop, `disk_loop`, and possibly worker threads (`[router] worker-threads`, `config.cpp:174`). For embedded, set the worker default to the minimum that works and name threads (`pthread_setname_np`: `lokinet-loop`, `lokinet-disk`) for readable traces.
6. **Signals.** The library must not install signal handlers. `grep -rn "signal(\|sigaction(" llarp` in compiled files. `SIGPIPE`: ART ignores it in app processes, but the probe executable must ignore it itself (done in Phase 0). libevent's bufferevents use `send`/`writev`; add `MSG_NOSIGNAL` awareness is not needed if `SIGPIPE` is ignored; state this requirement in the README for non-Android embedders.

## Task 4.8: Path configuration for the app (finding C6)

`[network] hops` and `paths` only log a warning (`config.cpp:561–573`). The real options are in `[paths]` (`config.cpp:1356–1620`): `client-hops`, `outbound-paths`, `inbound-paths`, `inbound-hops`, `build-timeout`, `ping-interval`, `max-missed-pings`, and others.

- Read each definition and record in `readme.md` a short table: name, default, range, effect, whether it applies to embedded clients.
- Provide a recommended `extra_config` block for the app, to be tuned with Phase 6 measurements:
  ```ini
  [paths]
  client-hops=2
  outbound-paths=<default>
  ```
- Embedded clients are not reachable (`[network] reachable` is `FullClientOnly`, `config.cpp:552–558`), so they need no inbound paths for serving; confirm they still build the inbound paths needed to receive replies, and that nothing is published.

## Task 4.9: Idle behaviour, Doze and data use

Measure on a device (not the emulator) with `lokinet-probe hold 3600` over adb, screen off:
- Wake-ups and CPU: `adb shell top -H -p <pid>` samples; `adb shell dumpsys batterystats` is not available per native process, so use CPU time from `/proc/<pid>/stat` before and after.
- Data: `/proc/<pid>/net/dev` is not per-process; use `adb shell cat /proc/net/xt_qtaguid/stats` on older devices or run on a dedicated test network and count at the router. Simpler: run the same hold on host and count bytes with `nethogs` or `ss -i`.
- Record: bytes per hour idle, packets per minute, number of timers firing per second (`strace -c -f -p` on host).

Then decide:
- If idle traffic is above roughly 1 MB/hour or timers fire more than about 5 times per second, look at `ping-interval`, the tick rate (`router.hpp:58` comment about ticks per second), RC/RID fetch intervals (`FETCH_INTERVAL`, `nodedb.cpp:457–459`) and expose the relevant ones.
- Doze: in Doze the process is frozen between maintenance windows unless the app holds a foreground service. After a freeze, timers fire late and connections are dead. Add `void resumed()` as an alias for `network_changed()` and document that the app should call it when the process becomes active again after a long pause (it can detect this with a wall-clock gap check; put a gap check in the router tick too: if `now - _last_tick > 30s` (`router.hpp:293–299`), treat it as a network change).

## Task 4.10: Robustness against hostile input (spot check)

Embedded clients parse data from relays and remotes. Not a full audit; check these specific points and record results:
- Session data with an unknown traffic type is dropped (`session.cpp:647–651`): yes.
- Embedded clients drop non-UDP, non-tunnelled datagrams (`session.cpp:662–665`): yes.
- Asserts reachable from network input (Phase 2 task 2.5 list) are converted.
- UDP from remote: `handle_udp_from_remote` validates the packet length and ports before use.
- `bt_dict_consumer` exceptions on malformed messages are caught at the message handler boundary and don't terminate the process: check `link_manager.cpp` handlers and `handle_session_message`.

## Verification checklist
Host:
- [ ] 50 start/stop cycles under ASan: no leaks, no hang.
- [ ] Stop 500 ms after start: returns within 5 s.
- [ ] Two instances connect side by side with different addresses and ports.
- [ ] No bootstrap available → constructor throws a clear error.
- [ ] `network_changed()` during `hold`: reconnects, and an open tunnel port still works afterwards (`tcp-echo` before and after on the same local port).
- [ ] Route switch test (namespaces): time from switch to `CONNECTED` again is under 10 s when `network_changed()` is called, and recorded for the no-call case.
- [ ] `status()` returns sensible values in each state.

Android (emulator, then one device), via `contrib/android-run.sh`:
- [ ] `connect` reaches connected.
- [ ] Log lines appear in `adb logcat -s lokinet`.
- [ ] Files appear only under the given data directory (`adb shell find /data/local/tmp -newer <marker>`).
- [ ] Second start is faster than the first (stored RCs used); times recorded.
- [ ] Airplane mode on for 20 s, then off, then `network_changed` (probe option `--netchange-on-sigusr1`): reconnects.
- [ ] Wi-Fi ↔ mobile switch on a real device: reconnects; time recorded.
- [ ] `hold 3600` with screen off: still connected or reconnects on wake; idle data and CPU recorded.
- [ ] All ABIs build; patch set regenerated and dry-run applies to upstream.

## Exit criteria
All boxes ticked, and the measurements table in the Log filled in.

## Risks and fallbacks
| Risk | Fallback |
|------|----------|
| Expired bootstrap RC is rejected and no fresh one exists | Decision point: obtain a current RC from a running 0.10 relay, or run our own relay for testing if that is possible without an oxend, or stop |
| Connection migration unsupported and close-and-reconnect is slow (path rebuild takes many seconds) | Keep a spare set of relay connections; pre-build paths on `network_changed`; accept and document the gap |
| Shell-user test passes but the app process behaves differently | Covered by the instrumented test in Phase 5 |
| Idle traffic too high for mobile data | Expose intervals; let the app stop the instance when it has been in the background for a long time, at the cost of reconnect latency |

## Log
(dated notes and measurement tables go here)
