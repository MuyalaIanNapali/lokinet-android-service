// tunnel-loopback-test: offline test of the TCP-over-QUIC splice code in llarp/ev/tcp.{hpp,cpp}.
//
// Two plain libquic endpoints on 127.0.0.1 stand in for the two ends of a Lokinet session:
//
//   test client ──TCP──► [A] local listener ──QUIC stream (2-byte port header)──► [B] ──TCP──► echo server
//
// No Lokinet router, relays or network are involved, so this runs in seconds and works under
// sanitizers.  The transport-specific half lives in a Harness (one per tunnel API generation);
// the test cases only use the Harness interface and plain sockets.
//
//   tunnel-loopback-test [CASE...]      (default: all cases)
// Exit code: number of failed cases.

#include <llarp/ev/tcp.hpp>
#include <llarp/util/logging.hpp>

#include <oxen/log.hpp>
#include <oxen/quic.hpp>
#include <oxen/quic/gnutls_crypto.hpp>
#include <oxenc/hex.h>

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::literals;
using namespace oxenc::literals;
namespace quic = oxen::quic;
using clk = std::chrono::steady_clock;

namespace
{
    // Same fixed tunnel credentials as llarp/session/session.cpp.
    constexpr auto TUNNEL_SEED = "0000000000000000000000000000000000000000000000000000000000000000"_hex;
    constexpr auto TUNNEL_PUBKEY = "3b6a27bcceb6a42d62a3a8d02a6f0d73653215771de243a63ac048a18b59da29"_hex;

    // ------------------------------------------------------------------------------------------
    // Process introspection helpers

    long rss_kib()
    {
        std::ifstream f{"/proc/self/status"};
        std::string line;
        while (std::getline(f, line))
            if (line.starts_with("VmRSS:"))
                return std::stol(line.substr(6));
        return -1;
    }

    int open_fds()
    {
        int n = 0;
        if (auto* d = ::opendir("/proc/self/fd"))
        {
            while (auto* e = ::readdir(d))
                if (e->d_name[0] != '.')
                    n++;
            ::closedir(d);
        }
        return n - 1;  // the opendir fd itself
    }

    // Returns the local addresses (hex, as in /proc/net/tcp{,6}) of LISTEN sockets on `port`.
    std::vector<std::string> listen_addrs(uint16_t port)
    {
        std::vector<std::string> out;
        for (auto file : {"/proc/net/tcp", "/proc/net/tcp6"})
        {
            std::ifstream f{file};
            std::string line;
            std::getline(f, line);  // header
            while (std::getline(f, line))
            {
                std::istringstream is{line};
                std::string sl, local, remote, st;
                is >> sl >> local >> remote >> st;
                if (st != "0A")  // LISTEN
                    continue;
                auto colon = local.rfind(':');
                if (std::stoul(local.substr(colon + 1), nullptr, 16) == port)
                    out.push_back(local.substr(0, colon));
            }
        }
        return out;
    }

    // ------------------------------------------------------------------------------------------
    // Plain-socket helpers (test side)

    int tcp_connect(uint16_t port)
    {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0)
        {
            ::close(fd);
            return -1;
        }
        timeval tv{10, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        return fd;
    }

    bool send_all(int fd, const unsigned char* p, size_t n)
    {
        while (n)
        {
            auto r = ::send(fd, p, std::min<size_t>(n, 65536), MSG_NOSIGNAL);
            if (r <= 0)
                return false;
            p += r;
            n -= static_cast<size_t>(r);
        }
        return true;
    }

    std::vector<unsigned char> random_bytes(size_t n, uint64_t seed)
    {
        std::vector<unsigned char> v(n);
        std::mt19937_64 rng{seed};
        for (auto& c : v)
            c = static_cast<unsigned char>(rng());
        return v;
    }

    // Writes `data`, half-closes, reads everything back.  `read_delay` throttles the reader.
    // Returns the bytes received (or an empty optional if the connect failed).
    std::optional<std::vector<unsigned char>> roundtrip(
        uint16_t port, const std::vector<unsigned char>& data, std::chrono::microseconds read_delay = 0us,
        size_t read_chunk = 65536)
    {
        int fd = tcp_connect(port);
        if (fd < 0)
            return std::nullopt;
        std::thread tx{[&] {
            send_all(fd, data.data(), data.size());
            ::shutdown(fd, SHUT_WR);
        }};
        std::vector<unsigned char> got, buf(read_chunk);
        got.reserve(data.size());
        while (true)
        {
            auto r = ::recv(fd, buf.data(), buf.size(), 0);
            if (r <= 0)
                break;
            got.insert(got.end(), buf.begin(), buf.begin() + r);
            if (read_delay.count())
                std::this_thread::sleep_for(read_delay);
        }
        tx.join();
        ::close(fd);
        return got;
    }

    // Echo server on 127.0.0.1: echoes until the peer half-closes, then half-closes back.
    class EchoServer
    {
        int lfd = -1;
        std::thread th;
        std::atomic<bool> stop{false};
        std::mutex m;
        std::vector<std::thread> workers;

      public:
        uint16_t port = 0;
        std::atomic<int> accepted{0};

        EchoServer()
        {
            lfd = ::socket(AF_INET, SOCK_STREAM, 0);
            int one = 1;
            ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            ::bind(lfd, reinterpret_cast<sockaddr*>(&a), sizeof(a));
            ::listen(lfd, 512);
            socklen_t len = sizeof(a);
            ::getsockname(lfd, reinterpret_cast<sockaddr*>(&a), &len);
            port = ntohs(a.sin_port);
            timeval tv{0, 200'000};
            ::setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            th = std::thread{[this] {
                while (!stop)
                {
                    int c = ::accept(lfd, nullptr, nullptr);
                    if (c < 0)
                        continue;
                    accepted++;
                    std::lock_guard l{m};
                    workers.emplace_back([c] {
                        std::vector<unsigned char> buf(65536);
                        while (true)
                        {
                            auto r = ::recv(c, buf.data(), buf.size(), 0);
                            if (r <= 0)
                                break;
                            if (!send_all(c, buf.data(), static_cast<size_t>(r)))
                                break;
                        }
                        ::shutdown(c, SHUT_WR);
                        ::close(c);
                    });
                }
            }};
        }
        ~EchoServer()
        {
            stop = true;
            th.join();
            ::close(lfd);
            std::lock_guard l{m};
            for (auto& w : workers)
                w.join();
        }
    };

    // ------------------------------------------------------------------------------------------
    // Harness: the tunnel-implementation-specific half.

    struct Harness
    {
        virtual ~Harness() = default;
        // Creates (on side A) a local TCP listener forwarding to `dest_port` on side B's target
        // address (127.0.0.1).  Returns the listener port, 0 on failure.
        virtual uint16_t open(uint16_t dest_port) = 0;
        // Restricts which destination ports side B accepts.  Returns false if unsupported.
        virtual bool set_allowed(std::function<bool(uint16_t)> allowed) = 0;
        // Closes the A→B QUIC connection (as a path change or session loss would).
        virtual void reset_tunnel() = 0;
        virtual std::string name() const = 0;
    };

    // Shared base: a loop and two QUIC endpoints that know nothing about TCP yet.
    struct QuicPair
    {
        std::shared_ptr<quic::Loop> loop = std::make_shared<quic::Loop>();
        std::shared_ptr<quic::GNUTLSCreds> creds = quic::GNUTLSCreds::make_from_ed_keys(TUNNEL_SEED, TUNNEL_PUBKEY);
        std::shared_ptr<quic::Endpoint> ep_a, ep_b;
        std::shared_ptr<quic::Connection> conn_ab;

        void make_endpoints(quic::stream_open_callback on_b_stream)
        {
            ep_a = quic::Endpoint::endpoint(*loop, quic::Address{"127.0.0.1"s, 0});
            ep_b = quic::Endpoint::endpoint(*loop, quic::Address{"127.0.0.1"s, 0});
            ep_b->listen(creds, std::move(on_b_stream));
        }

        std::shared_ptr<quic::Connection> connect()
        {
            std::promise<void> up;
            auto fut = up.get_future();
            auto once = std::make_shared<std::atomic<bool>>(false);
            auto c = ep_a->connect(
                quic::RemoteAddress{TUNNEL_PUBKEY, "127.0.0.1"s, ep_b->local().port()},
                creds,
                quic::connection_established_callback{[&up, once](quic::Connection&) {
                    if (!once->exchange(true))
                        up.set_value();
                }});
            fut.wait_for(5s);
            return c;
        }
    };

    // Harness for the tunnel code as it exists before Phase 3 (TCPHandle::make_server with a
    // TCPConnection-returning hook; the receiving side reconstructed from the `#if 0` block in
    // llarp/session/session.cpp using TCPHandle::connect).
    struct LegacyHarness : Harness, QuicPair
    {
        std::vector<std::shared_ptr<llarp::TCPHandle>> listeners;
        std::vector<std::shared_ptr<llarp::TCPConnection>> conns;

        LegacyHarness()
        {
            loop->call_get([this] {
                make_endpoints([this](quic::Stream& stream) -> uint64_t {
                    auto prev = std::make_shared<std::optional<std::byte>>();
                    stream.set_data_callback([this, prev](quic::Stream& s, std::span<const std::byte> data) {
                        if (data.empty())
                            return;
                        uint16_t dest_port;
                        if (*prev)
                        {
                            std::array<std::byte, 2> b{**prev, data[0]};
                            dest_port = oxenc::load_big_to_host<uint16_t>(b.data());
                            data = data.subspan(1);
                        }
                        else if (data.size() >= 2)
                        {
                            dest_port = oxenc::load_big_to_host<uint16_t>(data.data());
                            data = data.subspan(2);
                        }
                        else
                        {
                            *prev = data[0];
                            return;
                        }
                        s.pause();
                        // TCPHandle::connect constructs a TCPConnection, whose constructor
                        // replaces this very data callback, destroying this lambda and its
                        // captures while it runs (finding A19).  Copy what we need first.
                        auto* self = this;
                        auto* ev = loop->get_event_base();
                        auto c = llarp::TCPHandle::connect(
                            ev, quic::Address{"127.0.0.1"s, 0}, s.shared_from_this(), dest_port);
                        if (!c)
                        {
                            s.close(11223322);
                            return;
                        }
                        self->conns.push_back(c);
                    });
                    return 0;
                });
            });
            conn_ab = connect();
        }

        uint16_t open(uint16_t dest_port) override
        {
            return loop->call_get([this, dest_port]() -> uint16_t {
                try
                {
                    auto h = llarp::TCPHandle::make_server(
                        *loop, [this, dest_port](bufferevent* bev, evutil_socket_t fd) -> llarp::TCPConnection* {
                            if (!conn_ab)
                                return nullptr;
                            auto s = conn_ab->open_stream<quic::Stream>(
                                [bev](quic::Stream&, std::span<const std::byte> d) {
                                    bufferevent_write(bev, d.data(), d.size());
                                });
                            std::string p(2, '\0');
                            oxenc::write_host_as_big(dest_port, p.data());
                            s->send(std::move(p));
                            auto c = std::make_shared<llarp::TCPConnection>(bev, fd, std::move(s));
                            conns.push_back(c);
                            return c.get();
                        });
                    listeners.push_back(h);
                    return h->port();
                }
                catch (const std::exception& e)
                {
                    std::fprintf(stderr, "listener failed: %s\n", e.what());
                    return 0;
                }
            });
        }

        bool set_allowed(std::function<bool(uint16_t)>) override { return false; }

        void reset_tunnel() override
        {
            loop->call_get([this] {
                if (conn_ab)
                    conn_ab->close_connection();
                conn_ab.reset();
            });
            conn_ab = connect();
        }

        std::string name() const override { return "legacy"; }

        ~LegacyHarness() override
        {
            loop->call_get([this] {
                conns.clear();
                listeners.clear();
                conn_ab.reset();
                ep_a.reset();
                ep_b.reset();
            });
        }
    };

    std::unique_ptr<Harness> make_harness() { return std::make_unique<LegacyHarness>(); }

    // ------------------------------------------------------------------------------------------
    // Test cases

    struct Ctx
    {
        Harness& h;
        EchoServer& echo;
    };

    using CaseFn = std::function<std::string(Ctx&)>;  // returns "" on pass, else the failure reason

    std::string check_roundtrip(uint16_t port, size_t n, uint64_t seed)
    {
        auto data = random_bytes(n, seed);
        auto got = roundtrip(port, data);
        if (!got)
            return "connect to local port failed";
        if (got->size() != data.size())
            return "received " + std::to_string(got->size()) + " of " + std::to_string(data.size()) + " bytes";
        if (*got != data)
            return "content mismatch";
        return "";
    }

    std::string case_small(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        return p ? check_roundtrip(p, 1024, 1) : "no listener";
    }

    std::string case_large(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        return p ? check_roundtrip(p, 100u << 20, 2) : "no listener";
    }

    std::string case_parallel(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        std::vector<std::future<std::string>> fs;
        for (int i = 0; i < 32; i++)
            fs.push_back(std::async(std::launch::async, [p, i] { return check_roundtrip(p, 4u << 20, 100 + i); }));
        for (auto& f : fs)
            if (auto r = f.get(); !r.empty())
                return r;
        return "";
    }

    std::string case_slow_reader(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        auto before = rss_kib();
        auto data = random_bytes(50u << 20, 3);
        std::atomic<long> peak{before};
        std::atomic<bool> done{false};
        std::thread mon{[&] {
            while (!done)
            {
                peak = std::max(peak.load(), rss_kib());
                std::this_thread::sleep_for(50ms);
            }
        }};
        auto got = roundtrip(p, data, 10ms, 64 * 1024);
        done = true;
        mon.join();
        if (!got)
            return "connect failed";
        if (*got != data)
            return "content mismatch (" + std::to_string(got->size()) + " bytes)";
        // 50 MiB of test data is resident already; allow 64 MiB of buffering on top.
        long growth = peak - before - (50 << 10);
        if (growth > (64 << 10))
            return "RSS grew by " + std::to_string(growth / 1024) + " MiB beyond the data size";
        return "";
    }

    std::string case_half_close(Ctx& c)
    {
        // roundtrip() already half-closes before reading; this case insists on a full echo of a
        // 1 MiB payload sent entirely before any read.
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        int fd = tcp_connect(p);
        if (fd < 0)
            return "connect failed";
        auto data = random_bytes(1u << 20, 4);
        std::thread tx{[&] {
            send_all(fd, data.data(), data.size());
            ::shutdown(fd, SHUT_WR);
        }};
        tx.join();
        std::vector<unsigned char> got, buf(65536);
        while (true)
        {
            auto r = ::recv(fd, buf.data(), buf.size(), 0);
            if (r <= 0)
                break;
            got.insert(got.end(), buf.begin(), buf.begin() + r);
        }
        ::close(fd);
        return got == data ? "" : "received " + std::to_string(got.size()) + " of " + std::to_string(data.size());
    }

    std::string case_many(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        if (auto r = check_roundtrip(p, 100, 5); !r.empty())
            return "warm-up: " + r;
        std::this_thread::sleep_for(500ms);
        int base = open_fds();
        for (int i = 0; i < 200; i++)
            if (auto r = check_roundtrip(p, 100, 1000 + i); !r.empty())
                return "connection " + std::to_string(i) + ": " + r;
        std::this_thread::sleep_for(1s);
        int after = open_fds();
        if (after > base + 2)
            return "open fds grew from " + std::to_string(base) + " to " + std::to_string(after);
        return "";
    }

    std::string case_refused(Ctx& c)
    {
        // Find a port with nothing listening.
        int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        socklen_t len = sizeof(a);
        ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
        uint16_t dead = ntohs(a.sin_port);
        ::close(s);

        auto p = c.h.open(dead);
        if (!p)
            return "no listener";
        int fd = tcp_connect(p);
        if (fd < 0)
            return "connect to local port failed";
        auto t0 = clk::now();
        char b;
        auto r = ::recv(fd, &b, 1, 0);
        ::close(fd);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
        if (r > 0)
            return "unexpected data";
        if (ms > 1000)
            return "close took " + std::to_string(ms) + " ms (want < 1000)";
        return "";
    }

    std::string case_not_allowed(Ctx& c)
    {
        if (!c.h.set_allowed([](uint16_t) { return false; }))
            return "allow-list not supported by this tunnel implementation";
        auto p = c.h.open(c.echo.port);
        int before = c.echo.accepted;
        int fd = p ? tcp_connect(p) : -1;
        if (fd < 0)
            return "connect to local port failed";
        char b;
        auto r = ::recv(fd, &b, 1, 0);
        ::close(fd);
        c.h.set_allowed([](uint16_t) { return true; });
        if (r > 0)
            return "unexpected data";
        if (c.echo.accepted != before)
            return "target was connected despite the allow-list";
        return "";
    }

    std::string case_tunnel_reset(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        int fd = tcp_connect(p);
        if (fd < 0)
            return "connect failed";
        auto data = random_bytes(4096, 6);
        send_all(fd, data.data(), data.size());
        std::this_thread::sleep_for(200ms);
        c.h.reset_tunnel();
        auto t0 = clk::now();
        std::vector<unsigned char> buf(65536);
        while (::recv(fd, buf.data(), buf.size(), 0) > 0)
        {
        }
        ::close(fd);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
        if (ms > 2000)
            return "old connection took " + std::to_string(ms) + " ms to close (want < 2000)";
        if (auto r = check_roundtrip(p, 4096, 7); !r.empty())
            return "same local port after reset: " + r;
        return "";
    }

    std::string case_lan_reachability(Ctx& c)
    {
        auto p = c.h.open(c.echo.port);
        if (!p)
            return "no listener";
        auto addrs = listen_addrs(p);
        if (addrs.empty())
            return "listener not found in /proc/net/tcp";
        for (auto& a : addrs)
            if (a != "0100007F")  // 127.0.0.1, little-endian hex
                return "listener bound to " + a + " (want 0100007F = 127.0.0.1)";
        return "";
    }

    const std::vector<std::pair<std::string, CaseFn>> CASES{
        {"small", case_small},
        {"large", case_large},
        {"slow-reader", case_slow_reader},
        {"half-close", case_half_close},
        {"many", case_many},
        {"parallel", case_parallel},
        {"refused", case_refused},
        {"not-allowed", case_not_allowed},
        {"tunnel-reset", case_tunnel_reset},
        {"lan-reachability", case_lan_reachability},
    };

}  // namespace

int main(int argc, char** argv)
{
    std::signal(SIGPIPE, SIG_IGN);
    oxen::log::add_sink(oxen::log::Type::Print, "stderr");
    oxen::log::reset_level(oxen::log::Level::warn);
    if (auto* lvl = std::getenv("LOG_LEVEL"))
        oxen::log::reset_level(oxen::log::level_from_string(lvl));

    std::set<std::string> want{argv + 1, argv + argc};
    for (auto& w : want)
        if (std::none_of(CASES.begin(), CASES.end(), [&](auto& c) { return c.first == w; }))
        {
            std::fprintf(stderr, "unknown case %s\n", w.c_str());
            return 64;
        }

    int failed = 0;
    for (auto& [name, fn] : CASES)
    {
        if (!want.empty() && !want.contains(name))
            continue;
        // Fresh harness and echo server per case so one failure can't poison the next.
        EchoServer echo;
        auto h = make_harness();
        Ctx ctx{*h, echo};
        auto t0 = clk::now();
        std::string r;
        auto fut = std::async(std::launch::async, [&] {
            try
            {
                return fn(ctx);
            }
            catch (const std::exception& e)
            {
                return std::string{"exception: "} + e.what();
            }
        });
        if (fut.wait_for(120s) != std::future_status::ready)
        {
            std::printf("FAIL %-17s [%s] timed out after 120 s\n", name.c_str(), h->name().c_str());
            std::fflush(stdout);
            std::_Exit(100 + failed);  // can't safely unwind a hung case
        }
        r = fut.get();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
        std::printf("%s %-17s [%s] %5lld ms%s%s\n",
                    r.empty() ? "PASS" : "FAIL",
                    name.c_str(),
                    h->name().c_str(),
                    static_cast<long long>(ms),
                    r.empty() ? "" : "  ",
                    r.c_str());
        std::fflush(stdout);
        if (!r.empty())
            failed++;
    }
    return failed;
}
