# Findings: defects and gaps in the current code

Found by reading the code on 2026-11-20. Line numbers refer to this tree as of that date and will drift as files change; the function names are the stable reference.

Severity: **S1** blocks the app, **S2** security or data-loss risk, **S3** reliability, **S4** maintainability.

Status values to fill in as work proceeds: `open`, `fixed (date)`, `won't fix (reason)`.

## A. TCP tunnel

Code: `llarp/session/session.cpp` (`struct TCPTunnel`, lines 42–268) and `llarp/ev/tcp.{hpp,cpp}`.

How the tunnel is meant to work: each `Session` owns a `TCPTunnel`. The tunnel runs a private QUIC endpoint whose packets are sent as session datagrams with traffic type `TUNNELED_QUIC`. The initiating side opens a local TCP listener per destination port. Each accepted TCP connection becomes one QUIC stream whose first two bytes are the destination port (big-endian). The receiving side should read those two bytes, open a TCP connection to that port locally, and splice the two together.

| ID | Sev | Where | Defect | Effect | Fix in |
|----|-----|-------|--------|--------|--------|
| A1 | S1 | `session.cpp:109–166` | The receiving-side stream handler is inside `#if 0`. It also calls `stream.set_stream_data_cb` and `stream.data_callback`, which don't exist in the current libquic (the names are `set_data_callback`, `set_close_callback`, `set_fin_callback`). | Inbound TCP streams are accepted and then ignored. TCP never works end to end. | 3.4 |
| A2 | S1 | `tcp.cpp:224` (`TCPHandle::connect`) and `tcp.cpp:251` (`_init_server`) | `sin_port = htonl(port)`. `sin_port` is 16 bits; on little-endian `htonl(443)` is `0xBB010000`, which truncates to `0`. | Outbound connects go to port 0 and fail. The listener only works because it always asks for port 0. | 3.1 |
| A3 | S2 | `tcp.cpp:250` | The local listener binds `INADDR_ANY`. | Any device on the same Wi-Fi can connect to the phone's tunnel port and reach the server as this user. The UDP mapping correctly uses `127.0.0.1` (`session.cpp:762`). | 3.1 |
| A4 | S2 | `session.cpp:109–166` (design) | No access control: the destination port comes from the remote and is used as is. | Once A1 is fixed, any Lokinet user could connect to any TCP port on the server host (database, admin ports). | 3.3 |
| A5 | S1 | `session.cpp:144` | The connect target is `FAKE_QUIC_ADDR` (`127.86.75.30`), the tunnel's dummy QUIC address, not a real service address. | Works only if the service listens on all loopback addresses. nginx bound to the TUN address or `127.0.0.1` is never reached. | 3.3, 3.4 |
| A6 | S3 | `tcp.cpp:30–46` (`tcp_read_cb`) | Reads at most 2048 bytes per event. libevent only calls the read callback again when new data arrives, so the rest waits. A return of 0 is not handled. | Large uploads stall or crawl. | 3.2 |
| A7 | S3 | `tcp.cpp:130–185` (`TCPConnection` ctor) | Back-pressure is based on `bufferevent_write` returning non-zero. It returns non-zero only on error; otherwise it buffers without limit. `pending_buffer` logic is therefore dead code, and is also wrong (it re-queues `data` twice on one branch). | A fast sender with a slow receiver grows memory without bound. | 3.2 |
| A8 | S3 | `tcp.cpp:75–95` (`tcp_event_cb`) | EOF or error closes the whole QUIC stream with `stream->close()`. No half-close. | A client that sends a request and shuts down its write side (valid HTTP/1.0 behaviour, some proxies) loses the response. | 3.2 |
| A9 | S3 | `session.cpp:56`, `:152`, `:252` | `_tcp_conns` is a vector that is only appended to. `TCPConnection::close` (`tcp.cpp:196`) only logs. | Every TCP connection leaks a socket, a bufferevent and a stream until the session ends. A long-lived app runs out of file descriptors. | 3.2 |
| A10 | S3 | `session.cpp:215–267` (`map_tcp_remote_port`) | Called twice for the same port, it makes a second listener, then `tcp_handles.emplace` fails and the new listener is destroyed, but its port is returned. | Second caller gets a dead port. | 3.5 |
| A11 | S3 | `session.cpp:66–73` (`reset`), called from the connection-closed callbacks | When the tunnelled QUIC connection closes, all listeners are destroyed. | Any hiccup kills the app's local port with no notification. | 3.5, 3.6 |
| A12 | S3 | `session.hpp:101`, `Session` constructors `session.cpp:316`, `:327` | Listeners (and UDP sockets, `udp_handles`) are owned by the `Session`. A session ends when its paths die or it idles out. | Local ports change whenever the session is re-established. OkHttp and WebRTC hold the old port. | 3.6 |
| A13 | S3 | `session.cpp:229–246` | A stream is opened on `quic_conn` right after `open_connection()` without waiting for the handshake. | Unknown whether libquic queues this or fails; must be tested and handled. | 3.9 |
| A14 | S3 | `tcp.cpp:98–113` | `BEV_OPT_THREADSAFE` and `LEV_OPT_THREADSAFE` are used although everything runs on one loop, and `TCPHandle::connect` deliberately doesn't use it. Raw `this`/`conn` pointers are captured in callbacks with no lifetime guard. | Inconsistent locking; use-after-free if a connection is destroyed while a callback is queued. | 3.2 |
| A15 | S4 | `session.cpp:68`, `:72`; `tcp.cpp:86`, `:120` | Normal events are logged at `critical`. | Log noise; real critical errors are hidden. | 2.4 |
| A16 | S4 | `session.cpp:147` | Stream closed with magic error code `11223322`. | The initiator can't tell "refused" from "failed". | 3.3 |
| A17 | S3 | `session.cpp:75–185` | The tunnel endpoint listens for inbound streams on every session, including on embedded clients that never serve anything. | Unneeded attack surface on the phone. | 3.3 |
| A18 | S3 | `tcp.cpp` (whole file) | No `TCP_NODELAY`, no connect timeout, no idle timeout. | Extra latency for small writes; hung connects never clean up. | 3.2 |
| A19 | S2 | `session.cpp:140–146` (the `#if 0` handler) with `tcp.cpp:130` (`TCPConnection` ctor) | Found 2026-11-20 by `tunnel-loopback-test`. The receiving handler runs inside the stream's data callback and calls `TCPHandle::connect`, whose `TCPConnection` constructor calls `stream->set_data_callback(...)`. That destroys the running lambda and its captures; the next use of a capture (`_tcp_conns.push_back`) is a use-after-free. It segfaults immediately. The upstream `FIXME` at line 140 hints at this. | Re-enabling the handler as written would let any remote crash the server with one stream. | 3.4 (`TunnelStreamAcceptor` installs the connection's callbacks only after leaving the header-reading callback) |

## B. Public API (`include/lokinet.hpp`, `llarp/lokinet.cpp`)

| ID | Sev | Where | Defect | Effect | Fix in |
|----|-----|-------|--------|--------|--------|
| B1 | S1 | `lokinet.hpp` | No `establish_tcp`. | TCP can't be used even after section A is fixed. | 3.7 |
| B2 | S3 | `lokinet.hpp` | No way to close a tunnel. | Ports and sessions accumulate. | 3.7 |
| B3 | S3 | `lokinet.hpp` | No status query, no own-address query. | The app can't show state or diagnose. | 4.6 |
| B4 | S3 | `lokinet.hpp` | No network-change hook. | See D5. | 4.5 |
| B5 | S3 | `lokinet.cpp:28` | `Lokinet(std::string config)` builds `llarp::Config{type, ini}` with no data directory, so `data_dir` is empty and becomes `.` (`config.cpp:133`). | On Android the working directory is `/`, which is not writable. | 4.2 |
| B6 | S3 | `lokinet.cpp:76–86` | `establish_udp` has a FIXME: names that aren't full `.loki` addresses (SNS names) are rejected. | Only raw addresses work. Acceptable for the app (it pins the server address); document it. | — |
| B7 | S3 | `lokinet.cpp:123–143` | `establish_udp_blocking` blocks on a future with no timeout. | A caller on the UI thread hangs if the session never establishes and the failure callback is not invoked. | 3.7 |
| B8 | S4 | `lokinet.cpp:107` | `suggested_mtu` is a hard-coded 1200 with a FIXME. | Possibly sub-optimal media packet size. | 6.6 (measure) |
| B9 | S3 | `lokinet.cpp:59–63` | The destructor calls `stop()` then `wait()` on the calling thread. | Blocks the caller (possibly the UI thread) for the whole shutdown. | 4.7 |

## C. Configuration and startup

| ID | Sev | Where | Defect | Effect | Fix in |
|----|-----|-------|--------|--------|--------|
| C1 | S3 | `router/router.cpp:466–471` | `if (_config.links.listen_addr && embedded()) _listen_address.set_port(0);` The port is set to 0 only when a listen address *was* configured. With no config, an embedded client binds the fixed default `0.0.0.0:1091` (`config.hpp:33`). The comment says the intent is port 0 for embedded. | A second `Lokinet` instance in the same process, or any other app using Lokinet on the phone, fails to bind. | 4.3 |
| C2 | S3 | `config/config.cpp:1270–1293` | `[bootstrap] add-node` only accepts file paths, and throws if the file does not exist. | The app must write bootstrap data to disk before starting; no in-memory option. | 4.4 |
| C3 | S3 | `CMakeLists.txt` (`LOKINET_BOOTSTRAP_FALLBACK_MAINNET`), `llarp/CMakeLists.txt:187–196` | `contrib/bootstrap/mainnet.signed` (0.9 format) is compiled into the library. | `Network::MAINNET` starts and then fails obscurely when the RC can't be parsed. | 4.4 |
| C4 | S3 | `config/config.cpp:1304–1311` | For embedded clients the default log type is `none`, and there is no Android sink. | Nothing appears in logcat. | 4.1 |
| C5 | S3 | `config/config.cpp:126–139` | `data-dir` must already exist or startup throws. | The app must create the directory first; document and check in JNI. | 4.2 |
| C6 | S4 | `config/config.cpp:561–573` | `[network] hops` and `paths` are no longer supported; the real options are in `[paths]` (`client-hops`, `outbound-paths`, `inbound-hops`, …). | The app plan refers to `hops`; it must use the `[paths]` names. | 4.8 |
| C7 | S3 | `contact/relay_contact.hpp:45` (`BLOCK_BOGONS`), `path/path.hpp:226` (`next_path_log_id`) | Process-wide mutable statics. | Two instances in one process share them. `BLOCK_BOGONS` is set from each instance's config (`router.cpp:475`), last one wins. | 4.7 |

## D. Android runtime

| ID | Sev | Where | Defect | Effect | Fix in |
|----|-----|-------|--------|--------|--------|
| D1 | S1 | `android/` | No JNI functions. `android/lokinet_android.cpp` is a placeholder. | Kotlin can't call the library. | 5 |
| D2 | S3 | `android/CMakeLists.txt` | The whole of liblokinet is linked with `--whole-archive` and default visibility. | Thousands of exported C++ symbols; larger file; symbol clashes possible with other native libraries in the app. | 5.5 |
| D3 | S4 | `llarp/android/ifaddrs.c`, `CMakeLists.txt` (`ANDROID_PLATFORM_SRC`) | Private copy of `getifaddrs`; not compiled in embedded mode; bionic has `getifaddrs` since API 24. | Dead code. | 1.5 |
| D4 | S3 | `llarp/context.cpp:46` | `assert(loop->call_get(...) == 42)`: a call with a side effect inside `assert`. | Harmless here, but shows release and debug builds can differ; audit for others. | 2.5 |
| D5 | S3 | `link/endpoint.cpp:84–98`, `link_manager.hpp:50` | No handling of network changes. Relay connections sit on the old network path until the 63-second idle timeout. | After Wi-Fi ↔ mobile, the app is offline for about a minute, and calls drop. | 4.5 |
| D6 | S3 | whole library | Never executed on Android. Unknowns: thread creation limits, `SIGPIPE` on closed sockets, behaviour in Doze. | Unknown. | 4.9, 6 |

## E. Build system

| ID | Sev | Where | Defect | Effect | Fix in |
|----|-----|-------|--------|--------|--------|
| E1 | S4 | `cmake/StaticBuild.cmake:148–158`, `external/oxen-libquic/cmake/StaticBuild.cmake` | NDK tool paths hard-code `linux-x86_64`. | The build fails on macOS or ARM Linux hosts. | 1.2 |
| E2 | S4 | `contrib/android-configure.sh` | `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` is needed because `external/nlohmann/CMakeLists.txt` declares `cmake_minimum_required(VERSION 3.1...3.14)`. | Workaround flag; will break when CMake removes the override. | 1.6 |
| E3 | S4 | `CMakeLists.txt:1–7` | `cmake_minimum_required(VERSION 3.13...3.24)` and `cmake_policy(SET CMP0135 OLD)`. | Deprecated policy use under CMake 4. | 1.1 |
| E4 | S4 | `cmake/StaticBuild.cmake:12–59`, `:253–323` | Versions, hashes and build rules for expat, unbound, sqlite3, zmq and zlib remain, all inside `if(LOKINET_FULL)`, which is now forced off. | Dead code that looks live. | 1.3 |
| E5 | S4 | `CMakeLists.txt` | Options that can no longer take effect: `LOKINET_JEMALLOC`, `WITH_SYSTEMD`, `LOKINET_AVX2`, `LOKINET_PEERSTATS`, `LOKINET_XSAN` (only for Debug), `CROSS_PLATFORM`, `CROSS_PREFIX`, `LOKINET_COVERAGE`, `LOKINET_STRIP`. Also a duplicate `find_package(PkgConfig REQUIRED)`. | Confusing. | 1.1 |
| E6 | S3 | both `StaticBuild.cmake` files | Dependencies are downloaded on every clean build from single upstream URLs (gmplib.org was unreachable on 2026-11-20). | Builds break when a mirror is down. | 1.4 |
| E7 | S4 | `CMakeLists.txt` (`warning_flags`) | `-Wno-deprecated-declarations`, `-Wno-unused-function`, `-Wno-unknown-pragmas` hide warnings. | Real problems are not visible. | 2.1 |
| E8 | S4 | build output | 1040 warnings in a three-ABI build; 921 are `-Wunused-command-line-argument` noise from dependency configure runs. The rest: 34 implicit fallthrough, 19 unterminated string initialisation, 17 sign compare, 12 unused parameter, 6 unused value, 6 parentheses equality, 4 unused lambda capture, 2 unused private field. | Noise. Some are in third-party code. | 2.2 |
| E9 | S4 | `external/oxen-libquic/cmake/StaticBuild.cmake` | gnutls is built with IDN support, which pulls in libidn2, libunistring and libiconv. Lokinet's QUIC uses raw public keys, not hostnames. | About three extra dependencies and several minutes of build time, and the source of one build failure already. | 1.8 |
| E10 | S4 | tree | No host (Linux) build script and no tests of any kind; the upstream `test/` folder was removed in the strip. | No fast feedback. | 0 |

## F. Code health (not blocking)

| ID | Sev | Where | Note | Fix in |
|----|-----|-------|------|--------|
| F1 | S4 | `link/link_manager.cpp:138`, `:440` | `#if 0` blocks in compiled files (reachability testing, client-to-client CC push with a `respond("FIXME!")`). | 7 |
| F2 | S4 | `llarp/rpc`, `auth`, `linux`, `consensus`, `vpn`, `dns` (server parts), `handlers/tun.*`, `router/route_poker.*` | Never compiled in embedded mode. | 7 |
| F3 | S4 | `llarp/` | About 130 TODO/FIXME markers. Review the ones in compiled files during Phase 3 and 4; don't try to fix all. | — |
| F4 | S4 | `session.cpp:316`, `:327` | Comment: "Maybe we should make this on demand rather than on construction?" Every session creates a QUIC endpoint even if no TCP is ever tunnelled. | 3.6 |

## Things that are already right

- `liblokinet-android.so` LOAD segments are aligned to `0x4000` (16 KB pages, required for Android 15+ devices).
- The UDP mapping binds `127.0.0.1` and gives each local source port its own pseudo-port (`session.cpp:754–798`), so coturn sees distinct 5-tuples.
- Dependency versions are recent: ngtcp2 1.15.0, gnutls 3.8.10, nettle 3.10.2, libsodium 1.0.20, zstd 1.5.7, fmt 11.1.4, spdlog 1.15, nlohmann 3.11.3, libevent 2.1.12.
- `Router::on_connected` / `on_disconnected` are thread-safe (they hop to the loop) and catch exceptions from callbacks.
- `SessionEndpoint::initiate_remote_session` is documented as safe to call from outside the loop (`handlers/session.hpp:203`).
