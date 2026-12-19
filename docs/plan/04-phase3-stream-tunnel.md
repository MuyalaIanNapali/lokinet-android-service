# Phase 3: Stream tunnel correctness

## Goal
Through one `lokinet_outbound_stream` port the app can make any number of TCP connections, sequentially and in parallel, to `<server>.loki:443`. Every connection behaves like plain TCP: data, half-close, full close, reset. Closing and reopening tunnels works. The server side only accepts the ports it is told to accept.

## Prerequisites
- Phase 0: a host build and `pair-test.sh`.
- Phases 1–2 are recommended but not required.

## Background: the 0.9 tunnel (`llarp/quic/tunnel.{hpp,cpp}`, ~4400 lines with the rest of `llarp/quic/`)
- **Outbound.** `TunnelManager::open(remote, port, on_open, bind_addr)` creates a `ClientTunnel` (`tunnel.hpp:144–159`).
  - Each tunnel holds a QUIC `Client` for the remote, a listening `uvw::TCPHandle`, the set of accepted TCP connections (`conns`), and a queue of connections waiting for a stream (`pending_incoming`).
  - Tunnels are keyed by a pseudo-port in `client_tunnels_` (`:163`).
- **Each accepted TCP connection** opens one QUIC stream whose initial data carries the destination port. `install_stream_forwarding` (`tunnel.cpp:91–138`) wires the TCP handle and the stream together:
  - TCP data → stream (`on_outgoing_data`)
  - stream data → TCP (`on_incoming_data`, `:55–80`)
  - TCP EOF (`EndEvent`) → `c.close()` → `CloseEvent` → `stream->close()`
  - stream close → `close_tcp_pair` → `tcp->close()`
  - TCP error → `stream->close(tunnel::ERROR_TCP)`.
- **Inbound.**
  - Embedded: `TunnelManager::listen(handler)` (`tunnel.hpp:64–74`) through `lokinet_inbound_stream_filter` / `lokinet_inbound_stream` (`lokinet_shared.cpp:745–800`).
  - Daemon: the `quic_listener` RPC (`llarp/rpc/rpc_server.cpp:264`).
  - With no listener, incoming connections are rejected (`tunnel.hpp:64` comment).

## Tasks

### 3.1 Verify loopback-only binding
- `lokinet_outbound_stream` with `local=NULL` binds `127.0.0.1:0` (`lokinet_shared.cpp:667`). An explicit `local` argument may bind anything. In the C API, reject non-loopback `local` addresses with `EINVAL`, so the JNI layer can't expose a tunnel to the LAN by mistake.
- Check where UDP binds for `lokinet_udp_bind` and `lokinet_udp_establish`, and record the result.
- Test: with `pair-test.sh` running, `ss -ltnup` for the probe processes shows only `127.0.0.1` listeners, apart from the Lokinet link socket.

### 3.2 Close and half-close (G1, G2)
Diagnose first:
- Run `pair-test.sh` with `--log-level debug` (or trace for `quic` categories) and follow one `GET` on both sides.
- Answer: when the backend closes, does the server-side `stream->close()` emit a QUIC stream reset or a FIN? Does the client receive it? Does the client's `close_tcp_pair` run? Write the answers in the Log.

Then design the fix. The likely shape:
- **TCP EOF on either side** (`EndEvent`): send a stream FIN (shut down the QUIC stream's write side), not `close()`. Keep reading the TCP side's counterpart.
  - Check the in-tree ngtcp2/libquic-0.9 `Stream` API for a "shutdown write" or "send FIN" call (in `llarp/quic/stream.hpp`).
  - If there is none, add one: `ngtcp2_conn_shutdown_stream_write`, or send the FIN flag on the next write.
- **Stream FIN from the peer:** after all buffered data is written to the TCP socket, call `tcp->shutdown()` (uvw `ShutdownEvent`) instead of `close()`.
- **Full teardown** happens when both directions are finished, or on error/reset. Error paths keep the current immediate close.
- **Pending data:** before closing a TCP handle because the stream closed, flush pending writes (uvw `write` completes asynchronously). Close in the write-completion callback or after `shutdown`, never dropping queued bytes.

Tests (`pair-test.sh` cases and probe options):
- [ ] `get … /index.html`: time to EOF minus time to first byte is under 1 s (it was about 30 s in the gate).
- [ ] 1 MiB download hash matches.
- [ ] Half-close: send a request, then `shutdown(SHUT_WR)`; the full response still arrives. Use `echo-server.py` on port 18081: send 1 MiB, shut down, read the 1 MiB back.
- [ ] Backend reset (echo server closes with RST via `SO_LINGER 0`): the client sees a reset or close within 1 s.

### 3.3 Reusing and reopening tunnels (G3)
- **`TunnelManager::close(id)`** (`tunnel.cpp:551–559`) must remove the `client_tunnels_` entry and close its QUIC client and connections. The `ClientTunnel` destructor (`:561–581`) already does the teardown, so erase the map entry.
- **Explain the gate failure:** the "Incoming quic packet to invalid/closed client" warnings came after a second `open()`. Find out whether the server kept sending to the old pseudo-port, or the new tunnel got a pseudo-port the server mapped to the old connection. Read `continue_connecting` and the pseudo-port handling around `tunnel.cpp:600–700`. Fix so that a closed tunnel's late packets are dropped silently and the new tunnel works.
- **Reconnect after loss:** if the QUIC connection of an open tunnel dies (remote restarted, path lost), new TCP connections to the same local port must trigger a new QUIC connection instead of failing forever. Check what `ClientTunnel` does today when `client` is closed. The app relies on the local port staying valid for the process lifetime.

Tests:
- [ ] `get --count 20 --reuse`: 20 sequential requests through one tunnel port all succeed.
- [ ] 16 parallel connections through one port succeed.
- [ ] `lokinet_close_stream`, then a new `lokinet_outbound_stream` to the same remote: works, with no "invalid/closed client" warnings.
- [ ] Restart the serving probe (its address changes, so use a fixed key, see 4.3), then a new connection on the old client port works within 30 s.

### 3.4 Inbound allow-list (server side)
- **Embedded:** `lokinet_inbound_stream(port)` accepts exactly that port, which is fine. Document that with no listener, inbound is refused.
- **Daemon:**
  - Check the `quic_listener` RPC: what it binds to, whether it requires authentication (the RPC endpoint is local, through oxenmq), and whether listeners persist across restarts (they don't; RPC state is in memory).
  - Add a config option so a SNApp can declare listeners without RPC: `[network] quic-listen=443` (multi-value, maps to `127.0.0.1:443` by default, or `port=host:port`).
  - Implement it in the daemon's endpoint start-up by calling the same `TunnelManager::listen(SockAddr)` that the RPC uses. This goes in the server patch and is the main daemon change.
- **Test** (Phase 6, daemon): a stream to a port not listed is refused promptly.

### 3.5 Load and resource tests
With `pair-test.sh` extended:
- [ ] 50 MiB download and 50 MiB upload (echo) with hashes; record throughput.
- [ ] Slow reader: the client reads 64 KiB every 10 ms during a 50 MiB download; client RSS stays bounded (record the peak).
- [ ] 200 sequential connections: open file descriptors return to baseline.
- [ ] Idle connection for 10 minutes, then data: still works (or closes cleanly). Check QUIC idle timeout and keep-alive in `llarp/quic/connection.cpp`.

### 3.6 Patch set
- Regenerate with `make-patches.sh`.
- Dry-run it against a fresh copy of the reference.
- Update `contrib/upstream-cmake.patch` if new files were added.

## Exit criteria
All tests above pass on host against mainnet, recorded in `progress.md` with numbers.

## Risks
- **The 0.9 QUIC layer** (`llarp/quic/`, its own wrapper around an old ngtcp2) may lack a clean half-close primitive. Then add the minimum needed and keep it in the patch.
- **Mainnet flakiness:** a failing test may be the network, not the code. Rerun failures; a case passes only if it passes 3 runs out of 3.

## Log
