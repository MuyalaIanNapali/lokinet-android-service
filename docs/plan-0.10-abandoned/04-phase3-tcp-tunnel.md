# Phase 3: TCP tunnel

## Goal
`Lokinet::establish_tcp("<addr>.loki", 443, …)` returns a `127.0.0.1` port that carries TCP reliably to the remote, stays valid for the life of the `Lokinet` instance, and the receiving side only forwards to ports the operator allowed.

This phase is the blocker for the app. It changes protocol code, so every change here also goes to the server daemon through the patch set.

## Prerequisites
- Phase 0: `tunnel-loopback-test`, `lokinet-probe`, `contrib/host.sh asan`, `contrib/make-patches.sh`.
- Recommended: Phase 2, so sanitizer output is clean before starting.

## Out of scope
- SNS name resolution for tunnel targets (finding B6).
- Passing the remote's identity to the backend service (see "Follow-up" at the end).
- Raw TCP over TUN between two full clients (traffic type `TCP`); untouched.

## Files touched
| File | Change |
|------|--------|
| `llarp/ev/tcp.hpp`, `llarp/ev/tcp.cpp` | Rewritten splice (`TCPConnection`), fixed `TCPHandle` |
| `llarp/session/session.hpp`, `llarp/session/session.cpp` | `TCPTunnel` receiving handler, error codes, reset behaviour, on-demand creation |
| `llarp/handlers/tunnel_manager.hpp`, `.cpp` (new) | Owns local listeners and UDP sockets with stable ports |
| `llarp/handlers/session.hpp`, `.cpp` | Owns the `TunnelManager` |
| `llarp/config/config.hpp`, `.cpp` | New options `tcp-tunnel-ports`, `tcp-tunnel-target` |
| `llarp/lokinet.cpp`, `include/lokinet.hpp` | `establish_tcp`, `close_tunnel`, timeouts |
| `llarp/CMakeLists.txt` | Add `handlers/tunnel_manager.cpp` to `lokinet-core-utils` |
| `contrib/upstream-cmake.patch` | Same addition for the upstream build file |
| `tools/*` | Enable the TCP subcommands and test cases |

## Background: how the pieces fit today

```
app socket ──TCP──► TCPHandle listener (127.0.0.1:Pl)        [initiator]
                      │ accept → tcpconn_hook
                      ▼
                    TCPConnection(bev, stream)
                      │ quic stream, first 2 bytes = dest port (big-endian)
                      ▼
                    TCPTunnel.quic_conn  (private QUIC endpoint, manual routing)
                      │ each QUIC packet → Session::send_session_data_message(…, TUNNELED_QUIC)
                      ▼
                    Lokinet session (paths, relays)
                      ▼
                    Session::recv_session_data_message → tcp_tunnel->quic_ep->manually_receive_packet   [receiver]
                      ▼
                    stream_opened callback  ← currently `#if 0`
                      ▼ (to be written)
                    TCPHandle::connect(target:dest_port) → TCPConnection(bev, stream) ──TCP──► nginx
```

Relevant constants: traffic types are defined in `llarp/handlers/tun.hpp:15–20` (`TUNNELED_QUIC = 3`). A `Session` is considered expired after `SESSION_TIMEOUT = 30s` without activity (`session.hpp:59`, `session.cpp:834`), which is why per-session listeners are not acceptable for the app.

## Wire format (unchanged, now written down)

- Transport: one QUIC connection per session, both sides use the fixed credentials `TUNNEL_SEED`/`TUNNEL_PUBKEY` (the session layer already authenticates and encrypts).
- One bidirectional QUIC stream per TCP connection, opened by the side that accepted the local TCP connection.
- Stream payload: 2 bytes destination port, big-endian, then the TCP byte stream.
- Stream FIN = TCP half-close in that direction.
- Stream reset/close with an application error code = abort. Codes (new, replacing `11223322`):

| Code | Name | Meaning |
|------|------|---------|
| 0 | `TUNNEL_OK` | Normal close |
| 1 | `TUNNEL_PORT_NOT_ALLOWED` | Destination port is not in the receiver's allow-list |
| 2 | `TUNNEL_CONNECT_FAILED` | Receiver could not connect to the target (refused, unreachable) |
| 3 | `TUNNEL_CONNECT_TIMEOUT` | Target did not accept within the timeout |
| 4 | `TUNNEL_PROTOCOL_ERROR` | Stream ended before the 2-byte header, or other malformed use |
| 5 | `TUNNEL_LOCAL_ERROR` | Socket error on the closing side after the connection was up |
| 6 | `TUNNEL_SHUTDOWN` | The tunnel or Lokinet instance is going away |

Define them as `inline constexpr uint64_t` in a `namespace llarp::session::tunnel_error` in `session.hpp`. Old peers that send `11223322` are treated as code 5.

Compatibility: nothing on the wire changes, so a patched client works against a patched daemon only (an unpatched daemon ignores the stream, as today).

---

## Task 3.1: `TCPHandle` fixes (findings A2, A3, A14, A18)

In `llarp/ev/tcp.cpp`:

1. `_init_server` (line 246): 
   - `_tcp.sin_addr.s_addr = htonl(INADDR_LOOPBACK);`
   - `_tcp.sin_port = htons(port);`
   - Flags: `LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE` (drop `LEV_OPT_THREADSAFE`).
   - Pass `sizeof(sockaddr_in)`, not `sizeof(sockaddr)`.
   - Register `tcp_err_cb` with `evconnlistener_set_error_cb` (it is defined but never installed).
2. `TCPHandle::connect` (line 220): new signature
   `static std::shared_ptr<TCPConnection> connect(quic::Loop& loop, const quic::Address& target, std::shared_ptr<quic::Stream> s, std::function<void(TCPConnection&)> on_closed);`
   - `target` carries address and port; build `sockaddr_in`/`sockaddr_in6` from it directly (no separate port argument, no `htonl`).
   - Create the bufferevent with `BEV_OPT_CLOSE_ON_FREE | BEV_OPT_DEFER_CALLBACKS` (deferred callbacks avoid re-entrancy when we write inside a read callback).
   - Set callbacks **before** `bufferevent_socket_connect` (today no callbacks are set on the connect side at all, so `BEV_EVENT_CONNECTED` is never seen).
   - Connect timeout: an `event` timer of 10 s owned by the `TCPConnection`; on expiry close the stream with `TUNNEL_CONNECT_TIMEOUT`.
3. `tcp_listen_cb` (line 98): create the bufferevent with `BEV_OPT_CLOSE_ON_FREE | BEV_OPT_DEFER_CALLBACKS`; if the connection hook returns `nullptr` (stream could not be opened), free the bufferevent instead of installing callbacks with a null argument (today that dereferences null later).
4. Set `TCP_NODELAY` on both accepted and connecting sockets (`setsockopt` after accept; after `BEV_EVENT_CONNECTED` for outgoing).
5. Remove `make_client`, `_init_client`, `_connect`, the `TCPHandle(quic::Loop&, quic::Address)` constructor and the `QUICTunnel` forward declaration: unused.

## Task 3.2: Rewrite `TCPConnection` (findings A6, A7, A8, A9, A14)

Replace the class with a small state machine. All methods run on the router loop.

```cpp
struct TCPConnection : std::enable_shared_from_this<TCPConnection>
{
    enum class State { CONNECTING, OPEN, CLOSED };

    // tuning
    static constexpr size_t READ_CHUNK      = 64 * 1024;   // bytes moved socket→stream per iteration
    static constexpr size_t STREAM_HIGH     = 512 * 1024;  // unsent stream bytes: stop reading socket
    static constexpr size_t STREAM_LOW      = 64 * 1024;   //   …resume reading socket
    static constexpr size_t SOCK_OUT_HIGH   = 256 * 1024;  // socket output buffer: pause stream
    static constexpr size_t SOCK_OUT_LOW    = 32 * 1024;   //   …resume stream

    TCPConnection(bufferevent* bev, std::shared_ptr<quic::Stream> stream, State initial,
                  std::function<void(TCPConnection&)> on_closed);
    ~TCPConnection();

    void start();                    // installs stream + bev callbacks; call once after make_shared
    void close(uint64_t code);       // abort both sides, idempotent
  private:
    void on_socket_readable();       // drain input → stream
    void on_socket_writable();       // output dropped below SOCK_OUT_LOW
    void on_socket_event(short what);
    void on_stream_data(std::span<const std::byte>);
    void on_stream_fin();            // remote half-closed
    void on_stream_closed(uint64_t code);
    void maybe_finish();             // both directions done → close(0)

    bufferevent* bev;
    std::shared_ptr<quic::Stream> stream;
    State state;
    bool sock_eof = false;           // we saw EOF from the socket and sent FIN on the stream
    bool stream_fin = false;         // we saw FIN from the stream
    bool sock_wr_shutdown = false;   // we called shutdown(SHUT_WR) on the socket
    std::function<void(TCPConnection&)> on_closed;
};
```

Rules:

**Socket → stream.** `on_socket_readable`: loop while the input evbuffer is non-empty: remove up to `READ_CHUNK` bytes into a `std::vector<std::byte>` and `stream->send(std::move(buf))`. This fixes A6. Back-pressure: `stream->enable_watermarks(STREAM_HIGH, alarm, STREAM_LOW, clear)` where `alarm` calls `bufferevent_disable(bev, EV_READ)` and `clear` calls `bufferevent_enable(bev, EV_READ)`. Also stop the drain loop as soon as `stream->watermark_status() == true`.

**Stream → socket.** `on_stream_data`: `bufferevent_write(bev, data.data(), data.size())` (libevent copies; a non-zero return is an allocation failure → `close(TUNNEL_LOCAL_ERROR)`). Then, if `evbuffer_get_length(bufferevent_get_output(bev)) > SOCK_OUT_HIGH`, call `stream->pause()`. In the constructor call `bufferevent_setwatermark(bev, EV_WRITE, SOCK_OUT_LOW, 0)` so the write callback fires when the output buffer drains to the low mark; `on_socket_writable` then calls `stream->resume()` and, if `stream_fin` is set and the output buffer is now empty, performs the deferred `shutdown(SHUT_WR)`. This replaces all of the `pending_buffer` logic and fixes A7. Delete `pending_buffer`.

**Half-close (A8).**
- Socket EOF (`BEV_EVENT_EOF`, possibly together with `BEV_EVENT_READING`): drain any remaining input, call `stream->send_fin()`, set `sock_eof`, disable `EV_READ`, call `maybe_finish()`.
- Stream FIN (`set_fin_callback`): set `stream_fin`; if the socket output buffer is empty, `shutdown(fd, SHUT_WR)` now, else do it from `on_socket_writable` when it drains (set the write low-watermark to 0 at that point so the callback fires on empty). Then `maybe_finish()`.
- `maybe_finish()`: when `sock_eof && stream_fin && sock_wr_shutdown` → `close(TUNNEL_OK)`.

**Errors.**
- `BEV_EVENT_ERROR` while `CONNECTING` → `close(TUNNEL_CONNECT_FAILED)`. While `OPEN` → `close(TUNNEL_LOCAL_ERROR)`.
- Stream closed by the peer (`set_close_callback`) with any code → free the socket (after a best-effort flush if the code is 0), no further stream calls.
- `close(code)`: if already `CLOSED` return. Set `CLOSED`; `stream->close(code)` unless the close came from the stream; clear the stream callbacks (set to no-ops) so nothing calls back into a dead object; `bufferevent_free(bev)`; `bev = nullptr`; finally `loop.call_soon([cb = std::move(on_closed), self = shared_from_this()] { cb(*self); })`. The owner erases its `shared_ptr` there, never inside one of the connection's own callbacks (fixes the use-after-free risk in A14).

**Connecting side.** Created in state `CONNECTING` with `stream->pause()` in effect. On `BEV_EVENT_CONNECTED`: cancel the connect timer, set `TCP_NODELAY`, state `OPEN`, `stream->resume()`, enable `EV_READ | EV_WRITE`. Bytes that arrived in the same stream chunk as the 2-byte header are written with `bufferevent_write` before the connect completes; libevent holds them until the socket is writable.

**Idle timeout.** None at this layer. HTTP keep-alive and the WebSocket manage their own; the session layer has its own liveness.

**Ownership (A9).** Owners (the tunnel, task 3.4/3.5) keep `std::unordered_map<TCPConnection*, std::shared_ptr<TCPConnection>>` and erase in `on_closed`.

**Callbacks.** bufferevent callbacks take `void*`: pass the raw `TCPConnection*`; safe because `bufferevent_free` runs in `close()` before the object can be destroyed and deferred callbacks for a freed bufferevent are cancelled by libevent. Stream callbacks capture a `std::weak_ptr<TCPConnection>`.

Remove the `assert(conn)` calls on callback arguments and replace with `if (!conn) return;`.

## Task 3.3: Receiving-side policy and config (findings A4, A5, A16, A17)

New options in `NetworkConfig` (`llarp/config/config.hpp`, defined in `NetworkConfig::define_config_options`, `config.cpp` near the existing `"srv"` option around line 715):

| Option | Type | Default | Flags | Meaning |
|--------|------|---------|-------|---------|
| `[network] tcp-tunnel-ports` | multi-value list of ports or ranges, e.g. `443`, `8000-8010` | empty | `ClientOnly` (allowed for embedded and full clients; relays don't serve) | Ports that remote peers may reach through the TCP tunnel. Empty means the instance accepts no inbound tunnel streams. |
| `[network] tcp-tunnel-target` | IPv4 or IPv6 address | unset | `ClientOnly` | Address the receiver connects to. Unset: the instance's TUN IPv4 address on a full client, `127.0.0.1` on an embedded client. |

Parsing: reuse the port/range parsing helpers used by the exit policy code (`llarp/net/policy.{hpp,cpp}`); if they don't fit, a ten-line parser into `std::vector<std::pair<uint16_t,uint16_t>>` is enough. Reject `0`. Store as members `tcp_tunnel_ports` and `std::optional<quic::Address> tcp_tunnel_target`.

Add a helper on `Router` or `SessionEndpoint`: `std::optional<quic::Address> tcp_tunnel_target_for(uint16_t port) const` which returns `nullopt` if the port is not allowed, else the target address with that port. The TUN-address default sits behind `#ifndef LOKINET_EMBEDDED_ONLY` and reads the local IPv4 from the TUN endpoint (`_r.tun_endpoint()`; use whichever accessor `handlers/tun.hpp` exposes for the interface address, the same value `router.cpp:649` logs as "Lokinet internal network").

Listening (A17): in the `TCPTunnel` constructor call `quic_ep->listen(...)` only when `tcp_tunnel_ports` is non-empty. An endpoint that does not listen can still connect out.

Document in `readme.md` and in the server notes (Phase 6): a server must set `tcp-tunnel-ports=443`; leaving it empty is the safe default.

## Task 3.4: Receiving-side stream handler (finding A1)

Replace the `#if 0` block (`session.cpp:109–166`) with a call into a small helper class in `tcp.{hpp,cpp}` so the loopback test can use the same code:

```cpp
// Reads the 2-byte port header from a freshly opened tunnel stream, asks `resolve` where to
// connect, and on success hands the stream to a TCPConnection.
class TunnelStreamAcceptor
{
  public:
    using resolver = std::function<std::optional<quic::Address>(uint16_t port)>;
    using adopt_fn = std::function<void(std::shared_ptr<TCPConnection>)>;
    static void attach(quic::Loop& loop, quic::Stream& stream, resolver resolve, adopt_fn adopt,
                       std::function<void(TCPConnection&)> on_closed);
};
```

Behaviour of `attach`:
1. Install a data callback holding a small heap state (`std::array<std::byte,2> hdr; uint8_t have = 0;`), plus a close callback and a fin callback that free the state.
2. On data: copy bytes into `hdr` until 2 are present; keep the remainder `rest`.
3. Port = big-endian of `hdr`. `auto target = resolve(port)`. If `nullopt` → `stream.close(TUNNEL_PORT_NOT_ALLOWED)`, log at `info` with the session remote and the port, return.
4. `stream.pause()`, then copy `rest` into an owned buffer and **leave the callback**: schedule steps 5–6 with `loop.call_soon(...)` holding `stream.shared_from_this()`. Replacing a stream's data callback from inside that same callback destroys the running lambda (finding A19, a crash found by `tunnel-loopback-test` in Phase 0), so nothing in steps 5–6 may run inside it.
5. In the deferred call: `auto conn = TCPHandle::connect(loop, *target, stream, on_closed)`. If null → `stream.close(TUNNEL_CONNECT_FAILED)`.
6. `conn->start()` replaces the stream callbacks with the connection's. Write `rest` to the socket via the connection. `adopt(conn)`.
6. If the stream FINs or closes before 2 bytes arrived → `stream.close(TUNNEL_PROTOCOL_ERROR)`.

In `TCPTunnel`: the `stream_opened` lambda becomes
```cpp
auto stream_opened = [this](quic::Stream& stream) {
    TunnelStreamAcceptor::attach(session._r.loop, stream,
        [this](uint16_t p) { return session._r.tcp_tunnel_target_for(p); },
        [this](auto c) { conns.emplace(c.get(), std::move(c)); },
        [this, canary = std::weak_ptr{destructor_canary}](TCPConnection& c) {
            if (canary.lock()) conns.erase(&c); });
    return 0;
};
```

Limit: at most 256 concurrent inbound tunnel connections per session (constant `MAX_TUNNEL_CONNS`); above that, close new streams with `TUNNEL_LOCAL_ERROR`. This bounds what one remote can make the server open.

## Task 3.5: Initiating side inside `TCPTunnel` (findings A10, A11, A13)

Restructure `TCPTunnel` so it no longer owns listeners (they move to the `TunnelManager`, task 3.6). It offers one function:

```cpp
// Called by TunnelManager when a local TCP connection was accepted for this session.
// Returns false if the tunnel cannot take it right now (caller closes the socket).
bool splice_outbound(bufferevent* bev, uint16_t dest_port);
```

- If `!quic_conn`, call `open_connection()`.
- If the connection is not yet established (see 3.9), queue `{bev, dest_port}` in `pending` (max 64, 10 s timeout each) and flush the queue from the connection-established callback. Reading from the queued sockets stays disabled meanwhile.
- When established: `auto s = quic_conn->open_stream<quic::Stream>()`; send the 2-byte header; create `TCPConnection(bev, s, State::OPEN, on_closed)`, `start()`, store in `conns`.
- `reset()` (connection closed): close all `conns` with `TUNNEL_SHUTDOWN`, fail everything in `pending`, drop `quic_conn`. It does **not** touch listeners (they are no longer here), which fixes A11.
- Delete `tcp_handles`, `map_tcp_remote_port` and `Session::map_tcp_remote_port` (A10 disappears with them).
- Add `quic::opt::keep_alive{10s}` and an explicit `quic::opt::idle_timeout{45s}` to the tunnel endpoint's connect and listen options so an idle HTTP keep-alive connection doesn't lose its tunnel, and so a dead tunnel is noticed. Tunnel keep-alives also count as session activity (they pass through `send_session_data_message`, which calls `update_active`), keeping the session from expiring while TCP connections exist. When `conns` and `pending` are both empty for 60 s, close the tunnel connection so an unused session can expire normally.

On-demand creation (finding F4): make `Session::tcp_tunnel` lazy. Add `TCPTunnel& Session::tunnel()` that creates it on first use, and in `recv_session_data_message` (`session.cpp:666` and `:675`) create it when the first `TUNNELED_QUIC` datagram arrives. Remove the unconditional `make_unique` in both `Session` constructors (`:316`, `:327`).

## Task 3.6: `TunnelManager`: stable local ports (finding A12)

New class in `llarp/handlers/tunnel_manager.{hpp,cpp}`, one instance owned by `SessionEndpoint` (member `std::unique_ptr<TunnelManager> _tunnels`, created in the constructor; `session.hpp:30` already forward-declares a `TunnelManager`, which shows upstream intended this split).

```cpp
class TunnelManager
{
  public:
    explicit TunnelManager(SessionEndpoint& ep);

    // Returns the local port (creating the listener if needed).  Loop thread only.
    uint16_t open_tcp(const NetworkAddress& remote, uint16_t remote_port);
    uint16_t open_udp(const NetworkAddress& remote, uint16_t remote_port);

    // Closes the listener/socket and every connection made through it.  Returns false if unknown.
    bool close(uint16_t local_port);

    void close_all();                       // on shutdown
    void on_session_closed(const NetworkAddress& remote);   // called by SessionEndpoint
  private:
    struct TcpEntry { NetworkAddress remote; uint16_t remote_port; std::shared_ptr<TCPHandle> listener; };
    struct UdpEntry { NetworkAddress remote; uint16_t remote_port; std::unique_ptr<quic::UDPSocket> sock; /* port maps */ };
    std::unordered_map<uint16_t, TcpEntry> tcp_by_local;
    std::map<std::pair<NetworkAddress,uint16_t>, uint16_t> tcp_by_remote;   // de-duplication
    // same two maps for UDP
    SessionEndpoint& ep;
};
```

TCP accept path (the listener's connection hook):
1. Disable reading on the new bufferevent.
2. `ep.initiate_remote_session(remote, callback, timeout)`. It returns the existing session if there is one; the callback fires immediately if it is established, or later when it is, or with `!is_established()` on failure (`handlers/session.cpp:1087–1124`).
3. In the callback: on failure free the bufferevent (the app sees a reset and retries). On success call `session.tunnel().splice_outbound(bev, remote_port)`.
4. The hook signature in `tcp.hpp` changes from returning a `TCPConnection*` to `std::function<void(bufferevent*, evutil_socket_t)>`, because the connection object is now created later.

Guard: the lambda captures a weak canary of the manager; if the manager is gone when the callback fires, free the bufferevent.

UDP: move the body of `Session::setup_udp_mapping` (`session.cpp:754–798`) and `handle_udp_from_remote` (`session.cpp:700–752`) so that the `quic::UDPSocket` and the two port maps (`udp_client_ports`, `udp_remote_ports`, `next_udp_client_port`, `session.hpp:105–116`) live in `UdpEntry`. Sending: on a datagram from the app, look up the session with `initiate_remote_session`; if established, build the UDP packet exactly as today and call `send_session_data_message(packet, traffic_type::UDP)`; if not yet established, drop the datagram (UDP semantics; WebRTC/TURN retransmits). Receiving: `Session::handle_udp_from_remote` calls `ep.tunnels().deliver_udp(remote, packet)`, which finds the entry by `(remote, source port of the packet)` and writes to the app's address.

Why this matters for UDP too: WebRTC is given `turn:127.0.0.1:<port>` once per call; if the session re-establishes during the call the port must keep working.

Session re-establishment: nothing to do. The next accepted connection or datagram triggers `initiate_remote_session`, which builds a new session.

Shutdown: `SessionEndpoint` teardown calls `_tunnels->close_all()` before sessions are destroyed.

## Task 3.7: Public API (findings B1, B2, B7)

`include/lokinet.hpp` additions:

```cpp
#define LOKINET_HAVE_TCP 1

/// Establishes a TCP tunnel.  On success `info.local_port` is a listening port on 127.0.0.1;
/// every TCP connection made to it is forwarded to `remote`:`port`.  The port stays valid until
/// close_tunnel() or destruction, across session re-establishment.  The callbacks are invoked on
/// the Lokinet event-loop thread and must not block.
void establish_tcp(std::string_view remote, uint16_t port,
                   std::function<void(tunnel_info info)> on_established,
                   std::function<void(std::string errmsg)> on_failed);

tunnel_info establish_tcp_blocking(std::string_view remote, uint16_t port,
                                   std::chrono::milliseconds timeout = std::chrono::seconds{60});

/// Closes a tunnel previously returned by establish_tcp/establish_udp.  Safe from any thread.
/// Returns false if no such tunnel exists.
bool close_tunnel(uint16_t local_port);
```

Also add the `timeout` parameter (same default) to `establish_udp_blocking`; on timeout throw `std::runtime_error{"timed out"}` (B7). Update the doc comment of `tunnel_info::local_port` (it already mentions TCP).

`llarp/lokinet.cpp`:
- Factor the shared part of `establish_udp` (lines 72–121: parse address, `initiate_remote_session`, failure handling) into a static helper `establish(ctx, remote, port, proto, on_ok, on_fail)`.
- Inside the session-established callback (already on the loop): `ti.local_port = proto == tcp ? r.session_endpoint().tunnels().open_tcp(netaddr, port) : …open_udp(netaddr, port);` If the result is 0, call `on_fail`.
- Semantics: the tunnel is only created once the first session is established, so "established" tells the caller the remote is reachable. After that the port is stable.
- `close_tunnel`: `context->router->loop.call_get([&]{ return …tunnels().close(local_port); })`.
- Wrap user callbacks in `try/catch` with an error log, as `Router::on_connected` does (`router.cpp:958–965`).
- Blocking variants: `fut.wait_for(timeout)`; must not be called on the loop thread: add `assert(!loop.in_event_loop())` plus a thrown `std::logic_error` in release.

## Task 3.8: Tools and tests

- `tools/tunnel-loopback-test.cpp`: switch side B to `TunnelStreamAcceptor::attach` and side A to the new hook; enable all cases from Phase 0, including `not-allowed` (resolver returns `nullopt`) and `lan-reachability`.
- Add a second test binary `tools/session-tunnel-test.cpp` if a two-instance local setup is practical: two embedded `Lokinet` instances can't reach each other without relays, so this is only possible on the testnet; fold it into `lokinet-probe` instead (`tcp-echo` against a daemon, Phase 6).
- `lokinet-probe`: enable `tcp-echo` and `tcp-get`.

## Task 3.9: Resolve the open question on early streams (finding A13)

Before writing 3.5, check in a five-line experiment inside `tunnel-loopback-test`: call `open_stream` on a connection returned by `Endpoint::connect` before its established callback has fired.
- If it returns a usable stream whose data is sent after the handshake: the `pending` queue in 3.5 can be dropped; simplify.
- If it returns null or throws: keep the queue as designed.
Record the result in the Log.

## Task 3.10: Patch set

- `contrib/make-patches.sh`; inspect the patch: it should touch only the files listed at the top of this document.
- Update `contrib/upstream-cmake.patch` to add `handlers/tunnel_manager.cpp` to upstream's `llarp/CMakeLists.txt` `lokinet-core-utils` list.
- Dry-run against upstream: `patch -p1 --dry-run -d ~/AndroidStudioProjects/lokinet-upstream < 0001-lokinet-android.patch` (on a copy, since the clone's `llarp/` was made read-only).
- Full-client considerations to re-check when the daemon is built in Phase 6: `Session::recv_session_data_message` non-embedded branch (`session.cpp:672–679`) passes `TUNNELED_QUIC` to the tunnel as before; UDP for full clients still goes to the TUN endpoint, so the UDP half of `TunnelManager` is only exercised by embedded clients. The moved UDP code must keep `handle_udp_from_remote` reachable only for embedded (`_r.embedded()` branch, `session.cpp:656–669`).

## Verification checklist
Under `contrib/host.sh asan`:
- [ ] `tunnel-loopback-test small`, `large` (100 MiB each way, hashes equal), `parallel`.
- [ ] `slow-reader`: RSS growth stays under 64 MiB.
- [ ] `half-close`: full echo received after `shutdown(SHUT_WR)`.
- [ ] `many`: after 200 connections, open descriptor count equals the baseline.
- [ ] `refused`: client sees close within 1 s; log shows code 2.
- [ ] `not-allowed`: client sees close; log shows code 1.
- [ ] `tunnel-reset`: both sockets close within 2 s; a new connection on the same local port succeeds.
- [ ] `lan-reachability`: listener bound to `127.0.0.1`; additionally `ss -ltnp | grep <pid>` shows only `127.0.0.1:` entries.
- [ ] No ASan/UBSan/TSan report in any case.
- [ ] `lokinet-probe udp-echo` still works after the UDP move (needs testnet + a daemon; otherwise defer to Phase 6 and mark here).
- [ ] An embedded instance with empty `tcp-tunnel-ports` does not listen for tunnel streams (log line at startup; test by opening a stream to it in the loopback test with listening disabled).
- [ ] All three Android ABIs build.
- [ ] Patch dry-run applies cleanly to upstream.

## Exit criteria
All boxes ticked (the testnet-dependent one may be deferred to Phase 6 with a note).

## Risks and fallbacks
| Risk | Fallback |
|------|----------|
| libquic watermark or pause semantics differ from the header comments | Fall back to a simple bounded queue per direction in `TCPConnection` (drop to `close(TUNNEL_LOCAL_ERROR)` on overflow) and report throughput limits |
| Tunnelled QUIC over session datagrams has a low effective MTU (the tunnel endpoint is created with `disable_mtu_discovery`), giving poor throughput | Measure in Phase 6; tune `suggested_mtu`/initial packet size; this is not a correctness issue |
| Moving UDP into `TunnelManager` regresses the one thing that works | Do the TCP half first and verify; move UDP as a separate step with `udp-echo` before and after |
| Head-of-line blocking: all TCP connections to one remote share one QUIC connection and one session | Acceptable; note it in Phase 6 measurements |

## Follow-up (not in this phase)
The backend sees every tunnelled connection as coming from the target address itself (`127.0.0.1` or the TUN address), so nginx can't rate-limit per client. If per-client limits are needed, add optional PROXY protocol v2 output on the receiving side carrying an address derived from the remote's key. Decide after Phase 6.

## Log
(dated notes go here)
