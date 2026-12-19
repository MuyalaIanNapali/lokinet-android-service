# Phase 5: Helper executable and packaging

> **Changed 2026-11-20.** Phase 5 no longer builds a JNI library (`liblokinet-jni.so`). On request of the app's session (`route-app-traffic-lokinet`), approved by the owner for GPL licence separation, it builds a standalone GPLv3 helper program that the app runs as a child process. The contract is owned by the app: `the app's `HELPER_CONTRACT.md`` (v1, protocol 1). If anything here disagrees with the contract, the contract wins, and the difference must be raised with that session.

## Goal
`liblokinet_helper.so` is a position-independent executable, named `lib*.so` only so Android extracts it to `nativeLibraryDir`. It is built for `arm64-v8a`, `armeabi-v7a` and `x86_64`, with liblokinet and every dependency linked statically.

The helper implements the contract exactly:
- a JSON-lines control pipe on stdin/stdout;
- logs on stderr;
- loopback TCP and UDP tunnels to `.loki` hosts;
- exit on stdin EOF or SIGTERM.

The app never links, loads or includes Lokinet code.

## Prerequisites
- Phase 3: G1/G3 fixes, reusable tunnels and loopback-only binding. The contract depends on all of them.
- Phase 4:
  - data-dir node-database persistence **without** an identity key;
  - `lokinet_network_changed`;
  - a status call that doesn't block;
  - logging to a callback.

## Files
| Path | What |
|------|------|
| `helper/lokinet_helper.c` (or `.cpp`) | The program |
| `helper/json.{h,c}` | A minimal JSON-lines reader/writer for the fixed message shapes. No third-party JSON parser, to keep the binary small; nlohmann is already in the tree if C++ is used instead |
| `helper/CMakeLists.txt` | `add_executable(lokinet_helper …)` with `-fPIE -pie`, static liblokinet, `OUTPUT_NAME liblokinet_helper.so`-style naming (`SUFFIX ".so"`, `PREFIX "lib"`) |
| `helper/README.md` | Build, protocol summary, pointer to the contract |
| `contrib/licenses/` | GPLv3 text, every dependency licence, `SOURCE.md` (where the complete corresponding source is: this tree, the patch set, the build scripts, the NDK version) |

## Design

### Process structure
- **Main thread:** reads stdin line by line, parses requests and dispatches them. On EOF it starts shutdown.
- **One writer** serializes all stdout output (replies and events) under a mutex, one `write` per line.
- **Lokinet** runs its own threads (the context's event loop). C API calls happen from the dispatch thread or worker threads, never from Lokinet callbacks, because those must not block.
- **UDP relay:** `poll`/`epoll` over the loopback UDP sockets, forwarding to the Lokinet flow and back.
- **SIGTERM** is handled with a self-pipe or `signalfd`, and is treated like stdin EOF. SIGPIPE is ignored.
- **Exit:**
  - `lokinet_context_stop` is followed by `free`;
  - exit 0 within 5 s;
  - if stop hangs, a 5 s watchdog `_exit(1)`s.

### Start-up
1. **Arguments:** parse `--data-dir`, `--log-level` and `--netid`. Any unknown flag exits with code 2 and a message on stderr.
2. **Data directory and logging:** create `--data-dir`. Call `lokinet_set_data_dir(dir)` (Phase 4.2) for node-database persistence. **Never call `lokinet_set_keyfile`**, so the identity is ephemeral. Set the log level and route logs to stderr through `lokinet_set_logger`.
3. **Handshake:** print `{"ev":"hello","protocol":1,"version":"0.9.16-android.N"}`.
4. **Start Lokinet:**
   - `lokinet_context_start`, then emit `state:bootstrapping`.
   - Poll readiness every 500 ms with the non-blocking status call (Phase 4.6).
   - On ready, emit `state:ready`. Emit state again on every later change (ready → bootstrapping when paths are lost, and back).
   - If not ready after a configurable limit (default 300 s), emit `state:failed` and keep trying; the app decides whether to restart.

### Requests
| op | Implementation |
|----|----------------|
| `tcp` | Validate the host (`<52 base32z>.loki`; anything else is `bad_host`) and the port. If a live tunnel exists for `(tcp, host, port)`, return its port. Otherwise `lokinet_outbound_stream(result, "host:port", "127.0.0.1:0", ctx)` and reply with `result->local_port`. Each accepted connection is already its own stream inside liblokinet. EOF, half-close and reuse come from the Phase 3 fixes. Set `TCP_NODELAY` in liblokinet's accept handler (`llarp/quic/tunnel.cpp`), since the helper never sees the accepted sockets. |
| `udp` | Validate as above. Open a loopback `SOCK_DGRAM` socket on `127.0.0.1:0` and reply with its port. For each distinct source port that sends to it, create a flow on first packet: `lokinet_udp_bind(exposed_port, …)` with a fresh exposed port, then `lokinet_udp_establish` to `host:port`. Keep a map `src_port ↔ {socket_id, flowinfo}`. Forward datagrams both ways; replies go to the source port that opened the flow. A flow idle for 60 s is closed with `lokinet_udp_close`. |
| `status` | `{"state":…, "address": lokinet_address()}` |
| `network_changed` | `lokinet_network_changed(ctx)` (Phase 4.5) |
| `close` | Look up by `local_port`; `lokinet_close_stream` (TCP) or close the UDP socket and its flows. |

Error codes follow the contract:
- `not_ready` before the first ready;
- `bad_host`;
- `bad_request` for malformed JSON or a missing field;
- `timeout` for a `lokinet_outbound_stream` `ETIMEDOUT` or a UDP establish not done in 30 s;
- `unreachable` for other errno values;
- `internal`.

### Points where 0.9.16 can't do exactly what the contract says (recorded in the contract's notes section)
1. **"Answer when the tunnel is usable."** `lokinet_outbound_stream` returns the local port within milliseconds, before any path to the remote exists (6 ms in the gate run). The first TCP connection then waits while the path is built (about 4 s in the gate). The helper cannot know a TCP tunnel is usable without making a connection.

   **Agreed 2026-11-20:** reply as soon as the listener is bound; no self-probe. the app's timeouts cover the first path build, and the app pre-opens the server tunnel after READY. Contract §3 was updated to match.
2. **`tunnel_closed`.** 0.9.16 has no callback when an outbound tunnel's QUIC connection dies. Phase 3.3 changes liblokinet so the local port stays valid and reconnects on the next accepted connection, so a tunnel normally never "dies". The helper emits `tunnel_closed` only for failures it can see: a listener error, a `close` it performed, or a UDP flow that can't be re-established.
3. **UDP exposed ports.** The remote (coturn) sees our `.loki` address plus the exposed port of each bind. The helper allocates exposed ports itself, sequentially from 10000 and skipping ones in use. This is what makes the 5-tuples distinct.
4. **1200-byte payloads.** Must be measured (Phase 6, check 9). Lokinet 0.9 carries IP packets in path messages, and a 1200-byte UDP payload is expected to fit, but this is unverified.

### Security
- **Listeners:** every listener binds `127.0.0.1`. Reject a non-loopback bind in code, not by convention.
- **Hosts:** only `.loki` hosts. `.snode` and names that need ONS are rejected (`bad_host`).
- **Logging:** never log payloads, keys or full stream data, even at `debug`. Review the liblokinet log statements reached in helper mode at `debug` level for payload dumps (`buffer_printer` in `llarp/quic/tunnel.cpp` logs data at trace level only); force the helper's maximum level to `debug`.

## Build and packaging
- **CMake target:** `lokinet_helper`, linking `lokinet-amalgum`, `lokinet_shared.cpp` and the static dependencies. Link flags: `-pie`, `-Wl,--gc-sections`, `-Wl,-z,max-page-size=16384`, stripped.
- **`check-elf.sh`:** type `DYN` with an interpreter (`/system/bin/linker64` or `linker`), NEEDED limited to `libc`, `libm`, `libdl`, `liblog`, and 16 KB alignment.
- **Build script:** `contrib/android-configure.sh` builds `lokinet_helper` per ABI and copies it to `out/<abi>/liblokinet_helper.so`, keeping an unstripped copy.
- **App wrapper:** `the app's helper install script` copies `out/<abi>/liblokinet_helper.so` to `client/app/src/main/jniLibs/<abi>/` and the licence bundle to `client/app/src/main/assets/licenses/lokinet/`. **That script lives in the app's repo. Tell the app's session rather than editing it here** unless it is already this project's file (it was written from this project earlier; coordinate before changing it).
- **Licence bundle:**
  - `contrib/licenses/` contains `COPYING` (GPLv3), one file per dependency, and `SOURCE.md`.
  - `SOURCE.md` names the base commit, the patch set, the build scripts, the NDK version and where the source is offered.
  - Generate it from the Phase 7 `THIRD-PARTY-LICENSES.md` list.

## Tests
1. **Host build of the helper:** the same code, built for Linux.
   - `tools/helper-test.py` (Python, standard library only) starts it with a temporary data dir.
   - It checks `hello`, then `state:ready` (mainnet).
   - Then `tcp` to the pair-test server and an HTTP GET through the returned port, repeated 20 times on new connections (reuse).
   - Then `udp` to the UDP echo server from 3 different source ports, checking each gets a distinct flow (the server prints flow source ports) and replies return to the right socket.
   - Then `status`, `close`, a second `tcp` returning the same port (idempotence), a `bad_host` check and `bad_request` on garbage.
   - Closing stdin must exit with code 0 within 5 s; SIGTERM likewise.
2. **Warm start:** start, become ready, exit, start again with the same data dir. Measure the second start (target under 20 s, Phase 4.2). Check that no key file exists in the data dir.
3. **On device:**
   - `adb push` the helper and run the same Python test from the host through `adb shell` pipes (or `adb forward`).
   - Later, the app's instrumented tests with the real helper.
4. **Robustness:** 1,000 random malformed lines on stdin get `bad_request` replies and no crash. Requests arriving before ready get `not_ready`.

## Verification checklist
- [ ] 3 ABIs build; PIE executable; 16 KB aligned; only system libraries NEEDED
- [ ] Host `helper-test.py` passes
- [ ] Warm start measured; no key file written
- [ ] Device run passes
- [ ] Licence bundle complete
- [x] Contract notes agreed with the app's session (2026-11-20)

## Log
- 2026-11-20: Phase redefined from JNI library to helper executable (contract v1).
