// liblokinet_helper: standalone GPLv3 Lokinet helper program for an Android app.
//
// Implements the app's `HELPER_CONTRACT.md` (v1, protocol 1):
//   - control pipe: JSON lines, requests on stdin, replies/events on stdout, logs on stderr
//   - loopback TCP tunnels (lokinet_outbound_stream) and UDP relays (lokinet_udp_*) to .loki hosts
//   - exits on stdin EOF or SIGTERM (stops Lokinet within 5 s)
//
// The app never links or loads Lokinet: it runs this program as a child process and talks to it
// only through the pipe and the 127.0.0.1 ports it opens.  Built as a PIE executable named
// liblokinet_helper.so so Android extracts it to nativeLibraryDir.

#include <lokinet.h>

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <tuple>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <regex>
#include <set>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef HELPER_VERSION
#define HELPER_VERSION "0.9.16-android"
#endif

using json = nlohmann::json;
using namespace std::chrono_literals;
using clk = std::chrono::steady_clock;

namespace
{
    constexpr int PROTOCOL_VERSION = 1;
    constexpr auto UDP_IDLE_TIMEOUT = 60s;
    constexpr auto UDP_ESTABLISH_TIMEOUT = 30s;
    constexpr size_t MAX_DATAGRAM = 65535;

    lokinet_context* g_ctx = nullptr;
    std::atomic<bool> g_stopping{false};
    int g_wake_pipe[2] = {-1, -1};  // written to by the SIGTERM handler and stdin thread

    // ------------------------------------------------------------------------------------------
    // Output: one JSON object per line on stdout, serialised.

    std::mutex g_out_mutex;

    void emit(const json& j)
    {
        auto line = j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
        std::lock_guard l{g_out_mutex};
        size_t off = 0;
        while (off < line.size())
        {
            auto n = ::write(STDOUT_FILENO, line.data() + off, line.size() - off);
            if (n <= 0)
            {
                if (errno == EINTR)
                    continue;
                return;  // stdout gone: the parent is gone; stdin EOF will stop us
            }
            off += static_cast<size_t>(n);
        }
    }

    void reply_ok(int64_t id, json extra = json::object())
    {
        extra["id"] = id;
        extra["ok"] = true;
        emit(extra);
    }

    void reply_err(int64_t id, const std::string& code, const std::string& msg)
    {
        emit(json{{"id", id}, {"ok", false}, {"error", code}, {"message", msg}});
    }

    // ------------------------------------------------------------------------------------------
    // Logging: Lokinet logs go to stderr (the app forwards them to logcat).  Never to stdout.

    // Best effort: a failing stderr must never take the helper down.
    void write_stderr(const char* p, size_t n)
    {
        while (n > 0)
        {
            auto w = ::write(STDERR_FILENO, p, n);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                return;
            p += w;
            n -= static_cast<size_t>(w);
        }
    }

    void log_to_stderr(const char* msg, void*)
    {
        size_t n = std::strlen(msg);
        write_stderr(msg, n);
        if (n == 0 || msg[n - 1] != '\n')
            write_stderr("\n", 1);
    }

    void helper_log(const std::string& s)
    {
        auto line = "[helper] " + s + "\n";
        write_stderr(line.data(), line.size());
    }

    // ------------------------------------------------------------------------------------------
    // Request validation

    const std::regex LOKI_HOST{"^[a-z0-9]{52}\\.loki$"};

    bool valid_host(const std::string& h) { return std::regex_match(h, LOKI_HOST); }

    std::optional<uint16_t> valid_port(const json& j)
    {
        if (!j.is_number_integer())
            return std::nullopt;
        auto v = j.get<int64_t>();
        if (v < 1 || v > 65535)
            return std::nullopt;
        return static_cast<uint16_t>(v);
    }

    std::string errno_code(int e)
    {
        switch (e)
        {
            case ETIMEDOUT:
                return "timeout";
            case EHOSTDOWN:
                return "not_ready";
            case EINVAL:
                return "bad_request";
            default:
                return "unreachable";
        }
    }

    // ------------------------------------------------------------------------------------------
    // State tracking

    std::atomic<bool> g_ready{false};
    std::atomic<bool> g_ever_ready{false};

    void state_thread()
    {
        std::string last;
        const auto started = clk::now();
        bool failed_reported = false;
        while (!g_stopping)
        {
            int st = lokinet_status(g_ctx);
            bool ready = st == 0;
            g_ready = ready;
            if (ready)
                g_ever_ready = true;
            std::string now = ready ? "ready" : "bootstrapping";
            if (now != last)
            {
                emit(json{{"ev", "state"}, {"value", now}});
                last = now;
            }
            if (!g_ever_ready && !failed_reported && clk::now() - started > 300s)
            {
                emit(json{{"ev", "state"}, {"value", "failed"}, {"message", "not ready after 300 s"}});
                failed_reported = true;  // keep trying; the app decides whether to restart us
                last = "failed";
            }
            std::this_thread::sleep_for(500ms);
        }
    }

    // ------------------------------------------------------------------------------------------
    // TCP tunnels: lokinet_outbound_stream already gives a 127.0.0.1 listener on which every
    // accepted connection becomes its own stream (with TCP_NODELAY, EOF/half-close passthrough).

    struct TcpTunnel
    {
        std::string host;
        uint16_t port;
        int stream_id;
        uint16_t local_port;
    };

    std::mutex g_tunnels_mutex;
    std::map<std::pair<std::string, uint16_t>, TcpTunnel> g_tcp_by_remote;
    std::map<uint16_t, std::pair<std::string, uint16_t>> g_tcp_by_local;

    bool close_tcp(uint16_t local_port);

    // Requests run on their own threads (see the stdin reader), and `tcp`/`udp` must be idempotent
    // per (op, host, port) (contract §3).  Without this, concurrent requests for one destination
    // all missed the cache while the first was still being set up and each opened its own tunnel
    // (issue B: three requests in one write got three ports).  Requests for the same (op, host,
    // port) now run one after another; different destinations still run in parallel.
    std::unique_lock<std::mutex> lock_destination(char op, const std::string& host, uint16_t port)
    {
        static std::mutex m;
        static std::map<std::tuple<char, std::string, uint16_t>, std::shared_ptr<std::mutex>> locks;
        std::shared_ptr<std::mutex> lk;
        {
            std::lock_guard l{m};
            auto& slot = locks[{op, host, port}];
            if (!slot)
                slot = std::make_shared<std::mutex>();
            lk = slot;  // entries are tiny and per destination; they are kept for the process
        }
        // the map keeps the mutex alive, so the lock may outlive this function's shared_ptr
        return std::unique_lock<std::mutex>{*lk};
    }

    // True if something accepts TCP connections on 127.0.0.1:port.  The probe connection is
    // closed immediately; liblokinet then opens and closes one tunnel stream for it, which the
    // remote sees as a short connection (only done when the app re-requests a cached tunnel).
    bool local_port_listening(uint16_t port)
    {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return false;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
        ::close(fd);
        return ok;
    }

    void op_tcp(int64_t id, const json& req)
    {
        auto host = req.value("host", std::string{});
        auto port = valid_port(req.value("port", json{}));
        if (!valid_host(host))
            return reply_err(id, "bad_host", "host must be a <52 chars>.loki address");
        if (!port)
            return reply_err(id, "bad_request", "port must be 1-65535");
        if (!g_ever_ready)
            return reply_err(id, "not_ready", "lokinet is not ready yet");
        auto serial = lock_destination('t', host, *port);
        std::optional<TcpTunnel> cached;
        {
            std::lock_guard l{g_tunnels_mutex};
            if (auto it = g_tcp_by_remote.find({host, *port}); it != g_tcp_by_remote.end())
                cached = it->second;
        }
        if (cached)
        {
            // Idempotent, but only while the tunnel is alive: liblokinet aborts a tunnel whose
            // first path build fails and its listener goes away (finding G20).  The app asks again
            // after a failed connect, so check the listener before handing the same port back.
            if (local_port_listening(cached->local_port))
                return reply_ok(id, {{"local_port", cached->local_port}});
            helper_log("tcp tunnel on 127.0.0.1:" + std::to_string(cached->local_port) + " is dead; reopening");
            close_tcp(cached->local_port);
            emit(json{{"ev", "tunnel_closed"}, {"local_port", cached->local_port}});
        }
        lokinet_stream_result res{};
        auto remote = host + ":" + std::to_string(*port);
        lokinet_outbound_stream(&res, remote.c_str(), "127.0.0.1:0", g_ctx);
        if (res.error)
            return reply_err(id, errno_code(res.error), std::strerror(res.error));
        if (std::strcmp(res.local_address, "127.0.0.1") != 0)
        {
            // never expose a tunnel beyond loopback (lokinet refuses this too)
            lokinet_close_stream(res.stream_id, g_ctx);
            return reply_err(id, "internal", "tunnel not bound to 127.0.0.1");
        }
        TcpTunnel t{host, *port, res.stream_id, static_cast<uint16_t>(res.local_port)};
        {
            std::lock_guard l{g_tunnels_mutex};
            g_tcp_by_remote[{host, *port}] = t;
            g_tcp_by_local[t.local_port] = {host, *port};
        }
        helper_log("tcp tunnel " + std::to_string(*port) + " -> 127.0.0.1:" + std::to_string(t.local_port));
        reply_ok(id, {{"local_port", t.local_port}});
    }

    bool close_tcp(uint16_t local_port)
    {
        std::lock_guard l{g_tunnels_mutex};
        auto it = g_tcp_by_local.find(local_port);
        if (it == g_tcp_by_local.end())
            return false;
        auto rit = g_tcp_by_remote.find(it->second);
        if (rit != g_tcp_by_remote.end())
        {
            lokinet_close_stream(rit->second.stream_id, g_ctx);
            g_tcp_by_remote.erase(rit);
        }
        g_tcp_by_local.erase(it);
        return true;
    }

    // ------------------------------------------------------------------------------------------
    // UDP relays.
    //
    // For each `udp` request we open a loopback socket.  Every distinct local source port that
    // sends to it gets its own Lokinet flow (lokinet_udp_bind with a fresh exposed port +
    // lokinet_udp_establish), so the remote (coturn) sees a distinct 5-tuple per WebRTC socket.
    // Replies on a flow are sent back to the source port that opened it.  Idle flows expire.

    struct UdpRelay;

    struct UdpFlow
    {
        UdpRelay* relay = nullptr;
        sockaddr_in src{};                 // local app socket that opened this flow
        lokinet_udp_flowinfo remote{};     // remote .loki:port, socket_id of our bind
        int socket_id = -1;
        uint16_t exposed_port = 0;
        std::atomic<bool> established{false};
        std::atomic<bool> dead{false};
        clk::time_point last_activity = clk::now();
    };

    struct UdpRelay
    {
        int fd = -1;
        uint16_t local_port = 0;
        std::string host;
        uint16_t port = 0;
        std::mutex m;
        std::map<uint16_t, std::shared_ptr<UdpFlow>> flows;  // by app source port
    };

    std::mutex g_udp_mutex;
    std::map<uint16_t, std::shared_ptr<UdpRelay>> g_udp_by_local;
    std::map<std::pair<std::string, uint16_t>, uint16_t> g_udp_by_remote;
    std::set<uint16_t> g_exposed_in_use;
    uint16_t g_next_exposed = 10000;

    uint16_t alloc_exposed_port()
    {
        std::lock_guard l{g_udp_mutex};
        for (int i = 0; i < 50000; i++)
        {
            uint16_t p = g_next_exposed++;
            if (g_next_exposed < 10000)
                g_next_exposed = 10000;
            if (!g_exposed_in_use.count(p))
            {
                g_exposed_in_use.insert(p);
                return p;
            }
        }
        return 0;
    }

    void free_exposed_port(uint16_t p)
    {
        std::lock_guard l{g_udp_mutex};
        g_exposed_in_use.erase(p);
    }

    // Lokinet callbacks (run on Lokinet's thread; must not block)
    int udp_filter(void* user, const lokinet_udp_flowinfo* remote, void** flowdata, int* timeout)
    {
        auto* flow = static_cast<UdpFlow*>(user);
        // Only accept the flow coming back from the remote we're relaying to.
        if (std::strncmp(remote->remote_host, flow->remote.remote_host, sizeof(remote->remote_host)) != 0
            || remote->remote_port != flow->remote.remote_port)
            return EPERM;
        *flowdata = flow;
        *timeout = static_cast<int>(UDP_IDLE_TIMEOUT.count());
        return 0;
    }

    void udp_recv(const lokinet_udp_flowinfo*, const char* data, size_t len, void* flowdata)
    {
        auto* flow = static_cast<UdpFlow*>(flowdata);
        if (!flow || flow->dead)
            return;
        flow->last_activity = clk::now();
        ::sendto(flow->relay->fd, data, len, 0, reinterpret_cast<const sockaddr*>(&flow->src), sizeof(flow->src));
    }

    void udp_timeout(const lokinet_udp_flowinfo*, void* flowdata)
    {
        if (auto* flow = static_cast<UdpFlow*>(flowdata))
            flow->dead = true;
    }

    void udp_create_flow(void* user, void** flowdata, int* timeout)
    {
        *flowdata = user;
        *timeout = static_cast<int>(UDP_IDLE_TIMEOUT.count());
    }

    std::shared_ptr<UdpFlow> make_flow(UdpRelay& relay, const sockaddr_in& src)
    {
        auto flow = std::make_shared<UdpFlow>();
        flow->relay = &relay;
        flow->src = src;
        std::snprintf(flow->remote.remote_host, sizeof(flow->remote.remote_host), "%s", relay.host.c_str());
        flow->remote.remote_port = relay.port;
        flow->exposed_port = alloc_exposed_port();
        if (!flow->exposed_port)
            return nullptr;
        lokinet_udp_bind_result br{};
        if (int err = lokinet_udp_bind(flow->exposed_port, udp_filter, udp_recv, udp_timeout, flow.get(), &br, g_ctx))
        {
            helper_log(std::string{"udp bind failed: "} + std::strerror(err));
            free_exposed_port(flow->exposed_port);
            return nullptr;
        }
        flow->socket_id = br.socket_id;
        flow->remote.socket_id = br.socket_id;
        // Establish in the background; packets that arrive before that are dropped (UDP).
        std::thread{[flow] {
            auto deadline = clk::now() + UDP_ESTABLISH_TIMEOUT;
            while (!g_stopping && !flow->dead && clk::now() < deadline)
            {
                if (lokinet_udp_establish(udp_create_flow, flow.get(), &flow->remote, g_ctx) == 0)
                {
                    flow->established = true;
                    return;
                }
                std::this_thread::sleep_for(100ms);
            }
            flow->dead = true;
        }}.detach();
        return flow;
    }

    void close_flow(UdpFlow& flow)
    {
        flow.dead = true;
        if (flow.socket_id >= 0)
            lokinet_udp_close(flow.socket_id, g_ctx);
        free_exposed_port(flow.exposed_port);
    }

    // ------------------------------------------------------------------------------------------
    // Direct peer relays (`udp_peer`, for calls straight between two clients).
    //
    // Both clients bind the same Lokinet UDP port and accept flows only from each other's .loki
    // address, so A:P <-> B:P is one flow in each direction.  The app's loopback socket sends to
    // `local_port`; the first local source port that sends there owns the relay and gets the replies
    // (packets that arrive before it are queued, a few).  Another port takes over only once the owner
    // has been silent for PEER_APP_TAKEOVER (WebRTC's new socket after a network change); until then
    // other local senders are ignored, so another app cannot draw a running call's media (F43).
    // With `peer_ports` the app names its own source ports instead: only those are accepted, and the
    // one that sent last gets the replies at once (a new socket after a network change while the old
    // one still sends).
    //
    // Only one side dials: two sessions in opposite directions confuse both ends (each answers on
    // its own outbound session, so the other's outbound session sees nothing back and is dropped as
    // half open).  The client with the lower address dials (caller); the other answers on the
    // inbound session (answerer) and is the only one that publishes its introset, while any
    // answerer relay is open.

    struct PeerRelay
    {
        int fd = -1;
        uint16_t local_port = 0;
        std::string host;
        uint16_t port = 0;
        int socket_id = -1;
        lokinet_udp_flowinfo remote{};
        std::mutex m;
        sockaddr_in app{};
        bool have_app = false;
        clk::time_point app_last{};          // the owner's last packet
        clk::time_point last_foreign_log{};
        bool have_ports = false;              // peer_ports given: only these source ports
        std::set<uint16_t> ports;             // host order
        std::deque<std::string> pending;
        bool caller = false;
        std::atomic<bool> closed{false};
        std::atomic<bool> establishing{false};
        clk::time_point last_establish{};
    };

    constexpr size_t PEER_PENDING_MAX = 32;
    constexpr auto PEER_ESTABLISH_TIMEOUT = 60s;
    constexpr auto PEER_ESTABLISH_RETRY = 6s;  // > Lokinet's 5 s repeat-lookup filter
    constexpr auto PEER_APP_TAKEOVER = 15s;    // owner silence before another local port may take over

    std::map<uint16_t, std::shared_ptr<PeerRelay>> g_peer_by_local;          // under g_udp_mutex
    std::map<std::pair<std::string, uint16_t>, uint16_t> g_peer_by_remote;  // under g_udp_mutex
    // Closed relays stay allocated: a Lokinet callback may still hold the raw pointer.
    std::vector<std::shared_ptr<PeerRelay>> g_peer_graveyard;               // under g_udp_mutex
    int g_answerers = 0;                                                     // under g_udp_mutex

    int peer_filter(void* user, const lokinet_udp_flowinfo* remote, void** flowdata, int* timeout)
    {
        auto* relay = static_cast<PeerRelay*>(user);
        if (relay->closed
            || std::strncmp(remote->remote_host, relay->remote.remote_host, sizeof(remote->remote_host)) != 0
            || remote->remote_port != relay->port)
            return EPERM;
        *flowdata = relay;
        *timeout = static_cast<int>(UDP_IDLE_TIMEOUT.count());
        return 0;
    }

    void peer_recv(const lokinet_udp_flowinfo*, const char* data, size_t len, void* flowdata)
    {
        auto* relay = static_cast<PeerRelay*>(flowdata);
        if (!relay || relay->closed)
            return;
        std::lock_guard l{relay->m};
        if (relay->have_app)
            ::sendto(relay->fd, data, len, 0, reinterpret_cast<const sockaddr*>(&relay->app), sizeof(relay->app));
        else if (relay->pending.size() < PEER_PENDING_MAX)
            relay->pending.emplace_back(data, len);
    }

    void peer_timeout(const lokinet_udp_flowinfo*, void*)
    {
        // the next packet either way opens a new flow
    }

    void peer_create_flow(void* user, void** flowdata, int* timeout)
    {
        *flowdata = user;
        *timeout = static_cast<int>(UDP_IDLE_TIMEOUT.count());
    }

    // Make sure we have a session to the peer (it may not be published yet: keep trying).
    void peer_establish(const std::shared_ptr<PeerRelay>& relay)
    {
        if (relay->establishing.exchange(true))
            return;
        relay->last_establish = clk::now();
        std::thread{[relay] {
            const auto deadline = clk::now() + PEER_ESTABLISH_TIMEOUT;
            while (!g_stopping && !relay->closed && clk::now() < deadline)
            {
                const auto t0 = clk::now();
                int r = lokinet_udp_establish(peer_create_flow, relay.get(), &relay->remote, g_ctx);
                helper_log("udp peer " + std::to_string(relay->port) + ": dial "
                           + (r == 0 ? std::string{"ok"} : std::string{std::strerror(r)}) + " after "
                           + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count())
                           + " ms");
                if (r == 0 || r == EADDRINUSE)  // EADDRINUSE: the peer reached us first
                    break;
                std::this_thread::sleep_for(PEER_ESTABLISH_RETRY);
            }
            relay->establishing = false;
        }}.detach();
    }

    void peer_from_app(PeerRelay& relay, const std::shared_ptr<PeerRelay>& keep, const sockaddr_in& src,
                       const char* data, size_t n)
    {
        {
            std::lock_guard l{relay.m};
            const auto now = clk::now();
            if (relay.have_ports)
            {
                // android (peer_ports): the app's own ports; the listed port that sent last gets the replies
                if (!relay.ports.count(ntohs(src.sin_port)))
                {
                    if (now - relay.last_foreign_log >= 10s)
                    {
                        relay.last_foreign_log = now;
                        helper_log("udp peer " + std::to_string(relay.port)
                                   + ": ignored a packet from an unlisted local port");
                    }
                    return;
                }
                relay.app = src;
                relay.app_last = now;
                if (!relay.have_app)
                {
                    relay.have_app = true;
                    for (auto& pkt : relay.pending)
                        ::sendto(relay.fd, pkt.data(), pkt.size(), 0,
                                 reinterpret_cast<const sockaddr*>(&relay.app), sizeof(relay.app));
                    relay.pending.clear();
                }
            }
            else if (!relay.have_app)
            {
                relay.app = src;
                relay.have_app = true;
                for (auto& pkt : relay.pending)
                    ::sendto(relay.fd, pkt.data(), pkt.size(), 0, reinterpret_cast<const sockaddr*>(&relay.app),
                             sizeof(relay.app));
                relay.pending.clear();
            }
            else if (src.sin_port != relay.app.sin_port)
            {
                if (now - relay.app_last < PEER_APP_TAKEOVER)
                {
                    // android (G56/F43): another local sender while the owner is active: ignore it
                    if (now - relay.last_foreign_log >= 10s)
                    {
                        relay.last_foreign_log = now;
                        helper_log("udp peer " + std::to_string(relay.port)
                                   + ": ignored a packet from another local port");
                    }
                    return;
                }
                helper_log("udp peer " + std::to_string(relay.port) + ": app socket moved (port "
                           + std::to_string(ntohs(relay.app.sin_port)) + " -> " + std::to_string(ntohs(src.sin_port))
                           + ")");
                relay.app = src;
            }
            relay.app_last = now;
        }
        if (lokinet_udp_flow_send(&relay.remote, data, n, g_ctx) != 0 && relay.caller
            && clk::now() - relay.last_establish > PEER_ESTABLISH_RETRY)
            peer_establish(keep);
    }

    void op_udp_peer(int64_t id, const json& req)
    {
        auto host = req.value("host", std::string{});
        auto port = valid_port(req.value("port", json{}));
        if (!valid_host(host))
            return reply_err(id, "bad_host", "host must be a <52 chars>.loki address");
        if (!port)
            return reply_err(id, "bad_request", "port must be 1-65535");
        if (!g_ever_ready)
            return reply_err(id, "not_ready", "lokinet is not ready yet");
        auto serial = lock_destination('p', host, *port);
        {
            std::lock_guard l{g_udp_mutex};
            if (auto it = g_peer_by_remote.find({host, *port}); it != g_peer_by_remote.end())
                return reply_ok(id, {{"local_port", it->second}});
            if (g_exposed_in_use.count(*port))
                return reply_err(id, "busy", "that Lokinet port is already in use by another relay");
            g_exposed_in_use.insert(*port);
        }
        auto release = [&] { free_exposed_port(*port); };
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // loopback only (contract §4)
        socklen_t al = sizeof(a);
        if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0
            || ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &al) != 0)
        {
            if (fd >= 0)
                ::close(fd);
            release();
            return reply_err(id, "internal", std::string{"udp socket: "} + std::strerror(errno));
        }
        auto relay = std::make_shared<PeerRelay>();
        {
            char* own = lokinet_address(g_ctx);
            relay->caller = own && std::string{own} < host;
            std::free(own);
        }
        relay->fd = fd;
        relay->local_port = ntohs(a.sin_port);
        relay->host = host;
        relay->port = *port;
        std::snprintf(relay->remote.remote_host, sizeof(relay->remote.remote_host), "%s", host.c_str());
        relay->remote.remote_port = *port;
        lokinet_udp_bind_result br{};
        if (int err = lokinet_udp_bind(*port, peer_filter, peer_recv, peer_timeout, relay.get(), &br, g_ctx))
        {
            ::close(fd);
            release();
            return reply_err(id, "internal", std::string{"udp bind: "} + std::strerror(err));
        }
        relay->socket_id = br.socket_id;
        relay->remote.socket_id = br.socket_id;
        bool publish;
        {
            std::lock_guard l{g_udp_mutex};
            g_peer_by_local[relay->local_port] = relay;
            g_peer_by_remote[{host, *port}] = relay->local_port;
            publish = !relay->caller && ++g_answerers == 1;
        }
        if (publish)
            lokinet_set_reachable(1, g_ctx);
        if (relay->caller)
            peer_establish(relay);
        [[maybe_unused]] auto w = ::write(g_wake_pipe[1], "p", 1);
        helper_log("udp peer relay " + std::to_string(*port) + " on 127.0.0.1:" + std::to_string(relay->local_port)
                   + (relay->caller ? " (caller)" : " (answerer)"));
        reply_ok(id, {{"local_port", relay->local_port}, {"role", relay->caller ? "caller" : "answerer"}});
    }

    constexpr size_t PEER_PORTS_MAX = 16;

    // android (peer_ports): the app names its own source ports for a direct relay; replaces any list.
    void op_peer_ports(int64_t id, const json& req)
    {
        auto lp = valid_port(req.value("local_port", json{}));
        if (!lp)
            return reply_err(id, "bad_request", "local_port must be 1-65535");
        auto list = req.value("ports", json{});
        if (!list.is_array() || list.empty() || list.size() > PEER_PORTS_MAX)
            return reply_err(id, "bad_request", "ports must list 1-" + std::to_string(PEER_PORTS_MAX) + " ports");
        std::set<uint16_t> ports;
        for (const auto& j : list)
        {
            auto v = valid_port(j);
            if (!v)
                return reply_err(id, "bad_request", "ports must be 1-65535");
            ports.insert(*v);
        }
        std::shared_ptr<PeerRelay> relay;
        {
            std::lock_guard l{g_udp_mutex};
            auto it = g_peer_by_local.find(*lp);
            if (it == g_peer_by_local.end())
                return reply_err(id, "bad_request", "no direct relay on that local_port");
            relay = it->second;
        }
        {
            std::lock_guard l{relay->m};
            relay->ports = std::move(ports);
            relay->have_ports = true;
            if (relay->have_app && !relay->ports.count(ntohs(relay->app.sin_port)))
                relay->have_app = false;  // replies wait (queued) for a listed port
            std::string names;
            for (auto p : relay->ports)
                names += (names.empty() ? "" : ",") + std::to_string(p);
            helper_log("udp peer " + std::to_string(relay->port) + ": app ports " + names);
        }
        reply_ok(id);
    }

    bool close_peer(uint16_t local_port)
    {
        std::shared_ptr<PeerRelay> relay;
        bool unpublish;
        {
            std::lock_guard l{g_udp_mutex};
            auto it = g_peer_by_local.find(local_port);
            if (it == g_peer_by_local.end())
                return false;
            relay = it->second;
            g_peer_by_local.erase(it);
            g_peer_by_remote.erase({relay->host, relay->port});
            g_peer_graveyard.push_back(relay);
            unpublish = !relay->caller && --g_answerers == 0;
        }
        relay->closed = true;
        lokinet_udp_close(relay->socket_id, g_ctx);
        free_exposed_port(relay->port);
        {
            std::lock_guard l{relay->m};
            ::close(relay->fd);
            relay->fd = -1;
        }
        if (unpublish)
            lokinet_set_reachable(0, g_ctx);
        return true;
    }

    void udp_relay_thread()
    {
        std::vector<char> buf(MAX_DATAGRAM);
        while (!g_stopping)
        {
            std::vector<std::shared_ptr<UdpRelay>> relays;
            std::vector<std::shared_ptr<PeerRelay>> peers;
            {
                std::lock_guard l{g_udp_mutex};
                for (auto& [p, r] : g_udp_by_local)
                    relays.push_back(r);
                for (auto& [p, r] : g_peer_by_local)
                    peers.push_back(r);
            }
            std::vector<pollfd> pfds;
            for (auto& r : relays)
                pfds.push_back({r->fd, POLLIN, 0});
            for (auto& r : peers)
                pfds.push_back({r->fd, POLLIN, 0});
            pfds.push_back({g_wake_pipe[0], POLLIN, 0});
            ::poll(pfds.data(), pfds.size(), 250);
            if (pfds.back().revents & POLLIN)
            {
                char c;
                while (::read(g_wake_pipe[0], &c, 1) > 0)
                {
                }
            }
            for (size_t i = 0; i < relays.size(); i++)
            {
                if (!(pfds[i].revents & POLLIN))
                    continue;
                auto& r = *relays[i];
                for (;;)
                {
                    sockaddr_in src{};
                    socklen_t sl = sizeof(src);
                    auto n = ::recvfrom(r.fd, buf.data(), buf.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&src), &sl);
                    if (n < 0)
                        break;
                    if (src.sin_addr.s_addr != htonl(INADDR_LOOPBACK))
                        continue;  // only local apps may use the relay
                    uint16_t sport = ntohs(src.sin_port);
                    std::shared_ptr<UdpFlow> flow;
                    {
                        std::lock_guard l{r.m};
                        auto it = r.flows.find(sport);
                        if (it != r.flows.end() && !it->second->dead)
                            flow = it->second;
                        else
                        {
                            if (it != r.flows.end())
                            {
                                close_flow(*it->second);
                                r.flows.erase(it);
                            }
                            flow = make_flow(r, src);
                            if (flow)
                                r.flows[sport] = flow;
                        }
                    }
                    if (!flow || !flow->established)
                        continue;
                    flow->last_activity = clk::now();
                    lokinet_udp_flow_send(&flow->remote, buf.data(), static_cast<size_t>(n), g_ctx);
                }
            }
            for (size_t i = 0; i < peers.size(); i++)
            {
                if (!(pfds[relays.size() + i].revents & POLLIN))
                    continue;
                auto& r = *peers[i];
                for (;;)
                {
                    sockaddr_in src{};
                    socklen_t sl = sizeof(src);
                    ssize_t n;
                    {
                        std::lock_guard l{r.m};
                        if (r.fd < 0)
                            break;
                        n = ::recvfrom(r.fd, buf.data(), buf.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&src), &sl);
                    }
                    if (n < 0)
                        break;
                    if (src.sin_addr.s_addr != htonl(INADDR_LOOPBACK))
                        continue;  // only local apps may use the relay
                    peer_from_app(r, peers[i], src, buf.data(), static_cast<size_t>(n));
                }
            }
            // expire idle flows
            const auto now = clk::now();
            for (auto& r : relays)
            {
                std::lock_guard l{r->m};
                for (auto it = r->flows.begin(); it != r->flows.end();)
                {
                    if (it->second->dead || now - it->second->last_activity > UDP_IDLE_TIMEOUT)
                    {
                        close_flow(*it->second);
                        it = r->flows.erase(it);
                    }
                    else
                        ++it;
                }
            }
        }
    }

    void op_udp(int64_t id, const json& req)
    {
        auto host = req.value("host", std::string{});
        auto port = valid_port(req.value("port", json{}));
        if (!valid_host(host))
            return reply_err(id, "bad_host", "host must be a <52 chars>.loki address");
        if (!port)
            return reply_err(id, "bad_request", "port must be 1-65535");
        if (!g_ever_ready)
            return reply_err(id, "not_ready", "lokinet is not ready yet");
        auto serial = lock_destination('u', host, *port);
        {
            std::lock_guard l{g_udp_mutex};
            if (auto it = g_udp_by_remote.find({host, *port}); it != g_udp_by_remote.end())
                return reply_ok(id, {{"local_port", it->second}});
        }
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // loopback only (contract §4)
        socklen_t al = sizeof(a);
        if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0
            || ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &al) != 0)
        {
            if (fd >= 0)
                ::close(fd);
            return reply_err(id, "internal", std::string{"udp socket: "} + std::strerror(errno));
        }
        auto relay = std::make_shared<UdpRelay>();
        relay->fd = fd;
        relay->local_port = ntohs(a.sin_port);
        relay->host = host;
        relay->port = *port;
        {
            std::lock_guard l{g_udp_mutex};
            g_udp_by_local[relay->local_port] = relay;
            g_udp_by_remote[{host, *port}] = relay->local_port;
        }
        // let the relay thread pick up the new socket (a full pipe means a wake-up is pending)
        [[maybe_unused]] auto w = ::write(g_wake_pipe[1], "u", 1);
        helper_log("udp relay " + std::to_string(*port) + " on 127.0.0.1:" + std::to_string(relay->local_port));
        reply_ok(id, {{"local_port", relay->local_port}});
    }

    bool close_udp(uint16_t local_port)
    {
        std::shared_ptr<UdpRelay> relay;
        {
            std::lock_guard l{g_udp_mutex};
            auto it = g_udp_by_local.find(local_port);
            if (it == g_udp_by_local.end())
                return false;
            relay = it->second;
            g_udp_by_local.erase(it);
            g_udp_by_remote.erase({relay->host, relay->port});
        }
        {
            std::lock_guard l{relay->m};
            for (auto& [p, f] : relay->flows)
                close_flow(*f);
            relay->flows.clear();
        }
        ::close(relay->fd);
        return true;
    }

    // ------------------------------------------------------------------------------------------
    // Dispatch

    void handle_line(const std::string& line)
    {
        if (line.empty())
            return;
        json req;
        try
        {
            req = json::parse(line);
        }
        catch (const std::exception&)
        {
            return emit(json{{"id", nullptr}, {"ok", false}, {"error", "bad_request"}, {"message", "invalid JSON"}});
        }
        if (!req.is_object() || !req.contains("id") || !req["id"].is_number_integer() || !req.contains("op")
            || !req["op"].is_string())
        {
            json id = req.is_object() && req.contains("id") ? req["id"] : json{};
            return emit(json{{"id", id}, {"ok", false}, {"error", "bad_request"}, {"message", "need integer id and string op"}});
        }
        auto id = req["id"].get<int64_t>();
        auto op = req["op"].get<std::string>();
        try
        {
            if (op == "tcp")
                op_tcp(id, req);
            else if (op == "udp")
                op_udp(id, req);
            else if (op == "udp_peer")
                op_udp_peer(id, req);
            else if (op == "peer_ports")
                op_peer_ports(id, req);
            else if (op == "status")
            {
                char* addr = lokinet_address(g_ctx);
                json r{{"state", g_ready ? "ready" : "bootstrapping"}};
                if (addr && g_ever_ready)
                    r["address"] = addr;
                std::free(addr);
                reply_ok(id, r);
            }
            else if (op == "network_changed")
            {
                lokinet_network_changed(g_ctx);
                reply_ok(id);
            }
            else if (op == "close")
            {
                auto lp = valid_port(req.value("local_port", json{}));
                if (!lp)
                    return reply_err(id, "bad_request", "local_port must be 1-65535");
                if (close_tcp(*lp) || close_udp(*lp) || close_peer(*lp))
                    reply_ok(id);
                else
                    reply_err(id, "bad_request", "no tunnel on that local_port");
            }
            else
                reply_err(id, "bad_request", "unknown op");
        }
        catch (const std::exception& e)
        {
            reply_err(id, "internal", e.what());
        }
    }

    void on_sigterm(int)
    {
        g_stopping = true;
        if (g_wake_pipe[1] >= 0)
            [[maybe_unused]] auto r = ::write(g_wake_pipe[1], "t", 1);
    }

    [[noreturn]] void usage_exit(const std::string& msg)
    {
        auto s = "liblokinet_helper: " + msg +
            "\nusage: liblokinet_helper.so --data-dir <dir> [--log-level info|debug|warn] [--netid lokinet] [--hops 1-8]\n";
        write_stderr(s.data(), s.size());
        std::_Exit(2);
    }

}  // namespace

int main(int argc, char** argv)
{
    std::signal(SIGPIPE, SIG_IGN);

    std::string data_dir, log_level = "info", netid;
    // Relays per path for this client (plan R10, decided 2026-12-19: 2 client + 2 server hops, for
    // latency; Lokinet's default is 4).  --hops overrides.
    int hops = 2;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        auto need = [&]() -> std::string {
            if (i + 1 >= argc)
                usage_exit("missing value for " + a);
            return argv[++i];
        };
        if (a == "--data-dir")
            data_dir = need();
        else if (a == "--log-level")
            log_level = need();
        else if (a == "--netid")
            netid = need();
        else if (a == "--hops")
        {
            auto v = need();
            char* end = nullptr;
            long n = std::strtol(v.c_str(), &end, 10);
            if (end == v.c_str() || *end != '\0' || n < 1 || n > 8)
                usage_exit("--hops must be 1-8");
            hops = static_cast<int>(n);
        }
        else
            usage_exit("unknown flag " + a);
    }
    if (data_dir.empty())
        usage_exit("--data-dir is required");
    // Never log at trace: that level can dump packet contents (contract §3).
    if (log_level != "info" && log_level != "debug" && log_level != "warn" && log_level != "error")
        usage_exit("--log-level must be info, debug, warn or error");

    if (::pipe2(g_wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return 1;
    struct sigaction sa{};
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);

    lokinet_set_logger(log_to_stderr, nullptr);
    lokinet_log_level(log_level.c_str());
    if (!netid.empty())
        lokinet_set_netid(netid.c_str());

    emit(json{{"ev", "hello"}, {"protocol", PROTOCOL_VERSION}, {"version", HELPER_VERSION},
              {"features", json::array({"udp_peer", "peer_ports"})}});

    g_ctx = lokinet_context_new();
    if (int err = lokinet_set_data_dir(data_dir.c_str(), g_ctx))
    {
        emit(json{{"ev", "state"}, {"value", "failed"}, {"message", std::string{"data dir: "} + std::strerror(err)}});
        return 1;
    }
    if (lokinet_set_path_hops(hops, g_ctx) != 0)
    {
        emit(json{{"ev", "state"}, {"value", "failed"}, {"message", "bad hop count"}});
        return 1;
    }
    // No lokinet_set_keyfile(): the client .loki address is ephemeral (contract §2).
    if (lokinet_context_start(g_ctx) != 0)
    {
        emit(json{{"ev", "state"}, {"value", "failed"}, {"message", "lokinet failed to start"}});
        return 1;
    }

    std::thread states{state_thread};
    std::thread relay{udp_relay_thread};

    // stdin reader: requests are handled on their own threads so a slow request (tunnel set-up,
    // UDP establish) never blocks the others; replies may arrive out of order (contract §3).
    std::thread reader{[] {
        std::string pending;
        char buf[4096];
        for (;;)
        {
            auto n = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;  // EOF: the Service is gone
            pending.append(buf, static_cast<size_t>(n));
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos)
            {
                auto line = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                if (line.size() > 64 * 1024)
                    continue;
                std::thread{[line] { handle_line(line); }}.detach();
            }
            if (pending.size() > 64 * 1024)
                pending.clear();  // refuse absurdly long lines
        }
        g_stopping = true;
        [[maybe_unused]] auto r = ::write(g_wake_pipe[1], "e", 1);
    }};
    reader.detach();

    // Wait for stop (stdin EOF or SIGTERM).
    while (!g_stopping)
    {
        pollfd p{g_wake_pipe[0], POLLIN, 0};
        ::poll(&p, 1, 1000);
    }
    helper_log("stopping");

    // Watchdog: the contract requires exit within 5 s.
    std::thread{[] {
        std::this_thread::sleep_for(5s);
        helper_log("stop timed out; exiting");
        std::_Exit(1);
    }}.detach();

    relay.join();
    states.join();
    {
        std::lock_guard l{g_udp_mutex};
        for (auto& [p, r] : g_udp_by_local)
            ::close(r->fd);
    }
    lokinet_context_free(g_ctx);
    std::_Exit(0);  // detached request threads may still exist; skip static destructors
}
