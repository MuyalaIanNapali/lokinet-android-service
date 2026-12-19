// lokinet-probe: command-line client for manual and scripted checks of the embedded library.
//
// Uses only the public API in include/lokinet.hpp, so it also documents how that API is used.
//
//   lokinet-probe [options] connect
//   lokinet-probe [options] udp-echo ADDR.loki PORT [--count N] [--size BYTES] [--interval MS]
//   lokinet-probe [options] tcp-echo ADDR.loki PORT [--bytes N]          (needs LOKINET_HAVE_TCP)
//   lokinet-probe [options] tcp-get  ADDR.loki PORT [--host NAME] PATH   (needs LOKINET_HAVE_TCP)
//   lokinet-probe [options] hold SECONDS
//
// Options: --network testnet|mainnet  --data-dir DIR  --config FILE  --log-level LEVEL
//          --timeout SECONDS
// Exit codes: 0 success, 1 failure, 2 timeout, 64 usage.

#include <lokinet.hpp>

#include <oxen/log.hpp>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <numeric>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::literals;
using clk = std::chrono::steady_clock;

namespace
{
    constexpr int EXIT_OK = 0, EXIT_FAIL = 1, EXIT_TIMEOUT = 2, EXIT_USAGE = 64;

    struct Opts
    {
        std::string network = "testnet";
        std::optional<std::filesystem::path> data_dir;
        std::optional<std::filesystem::path> config_file;
        std::string log_level = "info";
        int timeout_s = 120;
        std::vector<std::string> args;  // subcommand and its arguments
    };

    [[noreturn]] void usage(const char* msg = nullptr)
    {
        if (msg)
            std::cerr << "error: " << msg << "\n\n";
        std::cerr << "usage: lokinet-probe [--network testnet|mainnet] [--data-dir DIR] [--config FILE]\n"
                     "                     [--log-level LEVEL] [--timeout SECONDS] SUBCOMMAND ...\n"
                     "subcommands:\n"
                     "  connect\n"
                     "  udp-echo ADDR.loki PORT [--count N] [--size BYTES] [--interval MS]\n"
#ifdef LOKINET_HAVE_TCP
                     "  tcp-echo ADDR.loki PORT [--bytes N]\n"
                     "  tcp-get  ADDR.loki PORT [--host NAME] PATH\n"
#endif
                     "  hold SECONDS\n";
        std::exit(EXIT_USAGE);
    }

    long to_long(const std::string& s, const char* what)
    {
        try
        {
            size_t pos = 0;
            long v = std::stol(s, &pos);
            if (pos != s.size())
                throw std::invalid_argument{""};
            return v;
        }
        catch (...)
        {
            usage(("invalid " + std::string{what} + ": " + s).c_str());
        }
    }

    Opts parse(int argc, char** argv)
    {
        Opts o;
        for (int i = 1; i < argc; i++)
        {
            std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc)
                    usage(("missing value for " + a).c_str());
                return argv[++i];
            };
            if (!o.args.empty())
                o.args.push_back(a);
            else if (a == "--network")
                o.network = next();
            else if (a == "--data-dir")
                o.data_dir = next();
            else if (a == "--config")
                o.config_file = next();
            else if (a == "--log-level")
                o.log_level = next();
            else if (a == "--timeout")
                o.timeout_s = static_cast<int>(to_long(next(), "timeout"));
            else if (a == "-h" || a == "--help")
                usage();
            else if (a.starts_with("--"))
                usage(("unknown option " + a).c_str());
            else
                o.args.push_back(a);
        }
        if (o.args.empty())
            usage();
        if (o.network != "testnet" && o.network != "mainnet")
            usage("--network must be testnet or mainnet");
        return o;
    }

    // Pulls "--name value" out of a subcommand argument list.
    std::optional<std::string> take_opt(std::vector<std::string>& v, const std::string& name)
    {
        for (size_t i = 0; i < v.size(); i++)
            if (v[i] == name)
            {
                if (i + 1 >= v.size())
                    usage(("missing value for " + name).c_str());
                auto val = v[i + 1];
                v.erase(v.begin() + static_cast<long>(i), v.begin() + static_cast<long>(i) + 2);
                return val;
            }
        return std::nullopt;
    }

    struct TempDir
    {
        std::filesystem::path path;
        bool owned = false;
        ~TempDir()
        {
            if (owned)
            {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }
        }
    };

    double ms_since(clk::time_point t) { return std::chrono::duration<double, std::milli>(clk::now() - t).count(); }

    std::unique_ptr<lokinet::Lokinet> start(const Opts& o, const std::filesystem::path& data_dir)
    {
        std::ostringstream ini;
        ini << "[router]\nnetid=" << (o.network == "testnet" ? "testnet" : "lokinet") << "\n";
        ini << "data-dir=" << data_dir.string() << "\n";
        ini << "[logging]\ntype=print\nlevel=" << o.log_level << "\n";
        if (o.config_file)
        {
            std::ifstream f{*o.config_file};
            if (!f)
                throw std::runtime_error{"cannot read config file " + o.config_file->string()};
            ini << "\n" << f.rdbuf();
        }
        return std::make_unique<lokinet::Lokinet>(ini.str());
    }

    // Waits for on_connected.  Returns false on timeout.
    bool wait_connected(lokinet::Lokinet& net, clk::time_point deadline)
    {
        auto prom = std::make_shared<std::promise<void>>();
        auto fut = prom->get_future();
        net.on_connected([prom] { prom->set_value(); }, /*persist=*/false);
        return fut.wait_until(deadline) == std::future_status::ready;
    }

    void print_stats(std::vector<double> v, size_t sent)
    {
        size_t recvd = v.size();
        double loss = sent ? 100.0 * static_cast<double>(sent - recvd) / static_cast<double>(sent) : 0;
        if (v.empty())
        {
            std::printf("received 0/%zu, loss 100%%\n", sent);
            return;
        }
        double jitter = 0;
        for (size_t i = 1; i < v.size(); i++)
            jitter += std::abs(v[i] - v[i - 1]);
        if (v.size() > 1)
            jitter /= static_cast<double>(v.size() - 1);
        std::sort(v.begin(), v.end());
        auto pct = [&](double p) { return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))]; };
        std::printf(
            "received %zu/%zu, loss %.1f%%, rtt min %.1f median %.1f p95 %.1f max %.1f ms, jitter %.1f ms\n",
            recvd,
            sent,
            loss,
            v.front(),
            pct(0.5),
            pct(0.95),
            v.back(),
            jitter);
    }

    int cmd_udp_echo(lokinet::Lokinet& net, std::vector<std::string> a, clk::time_point deadline)
    {
        long count = std::stol(take_opt(a, "--count").value_or("20"));
        long size = std::stol(take_opt(a, "--size").value_or("64"));
        long interval = std::stol(take_opt(a, "--interval").value_or("100"));
        if (a.size() != 2 || size < 8 || size > 65000 || count < 1)
            usage("udp-echo ADDR.loki PORT [--count N] [--size >=8] [--interval MS]");
        auto port = static_cast<uint16_t>(to_long(a[1], "port"));

        auto t0 = clk::now();
        lokinet::tunnel_info ti;
        try
        {
            ti = net.establish_udp_blocking(a[0], port);
        }
        catch (const std::exception& e)
        {
            std::printf("udp tunnel failed: %s\n", e.what());
            return EXIT_FAIL;
        }
        std::printf("udp tunnel to %s:%u on 127.0.0.1:%u in %.0f ms (mtu %u)\n",
                    ti.remote.c_str(), ti.remote_port, ti.local_port, ms_since(t0), ti.suggested_mtu);

        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dst.sin_port = htons(ti.local_port);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0)
        {
            std::perror("connect");
            return EXIT_FAIL;
        }

        std::vector<clk::time_point> sent_at(static_cast<size_t>(count));
        std::vector<double> rtts;
        std::mutex m;
        std::atomic<bool> done{false};
        std::thread rx{[&] {
            timeval tv{0, 200'000};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            std::vector<char> buf(65536);
            while (!done)
            {
                auto n = ::recv(fd, buf.data(), buf.size(), 0);
                if (n < 8)
                    continue;
                uint64_t seq;
                std::memcpy(&seq, buf.data(), 8);
                if (seq >= sent_at.size())
                    continue;
                std::lock_guard l{m};
                rtts.push_back(std::chrono::duration<double, std::milli>(clk::now() - sent_at[seq]).count());
            }
        }};

        std::vector<char> pkt(static_cast<size_t>(size), 'x');
        for (uint64_t seq = 0; seq < static_cast<uint64_t>(count) && clk::now() < deadline; seq++)
        {
            std::memcpy(pkt.data(), &seq, 8);
            {
                std::lock_guard l{m};
                sent_at[seq] = clk::now();
            }
            ::send(fd, pkt.data(), pkt.size(), 0);
            std::this_thread::sleep_for(std::chrono::milliseconds{interval});
        }
        std::this_thread::sleep_for(2s);
        done = true;
        rx.join();
        ::close(fd);

        std::lock_guard l{m};
        print_stats(rtts, static_cast<size_t>(count));
        return rtts.empty() ? EXIT_FAIL : EXIT_OK;
    }

#ifdef LOKINET_HAVE_TCP
    int tcp_connect_local(uint16_t port)
    {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dst.sin_port = htons(port);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0)
        {
            ::close(fd);
            return -1;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        return fd;
    }

    int cmd_tcp_echo(lokinet::Lokinet& net, std::vector<std::string> a)
    {
        long total = std::stol(take_opt(a, "--bytes").value_or("4096"));
        if (a.size() != 2 || total < 1)
            usage("tcp-echo ADDR.loki PORT [--bytes N]");
        auto port = static_cast<uint16_t>(to_long(a[1], "port"));

        auto t0 = clk::now();
        lokinet::tunnel_info ti;
        try
        {
            ti = net.establish_tcp_blocking(a[0], port);
        }
        catch (const std::exception& e)
        {
            std::printf("tcp tunnel failed: %s\n", e.what());
            return EXIT_FAIL;
        }
        std::printf("tcp tunnel to %s:%u on 127.0.0.1:%u in %.0f ms\n",
                    ti.remote.c_str(), ti.remote_port, ti.local_port, ms_since(t0));

        int fd = tcp_connect_local(ti.local_port);
        if (fd < 0)
        {
            std::perror("connect");
            return EXIT_FAIL;
        }

        std::vector<unsigned char> data(static_cast<size_t>(total));
        std::mt19937_64 rng{12345};
        for (auto& c : data)
            c = static_cast<unsigned char>(rng());

        auto t1 = clk::now();
        std::thread tx{[&] {
            size_t off = 0;
            while (off < data.size())
            {
                auto n = ::send(fd, data.data() + off, std::min<size_t>(65536, data.size() - off), MSG_NOSIGNAL);
                if (n <= 0)
                    break;
                off += static_cast<size_t>(n);
            }
            ::shutdown(fd, SHUT_WR);
        }};
        std::vector<unsigned char> got;
        got.reserve(data.size());
        std::optional<double> first_byte;
        std::vector<unsigned char> buf(65536);
        while (true)
        {
            auto n = ::recv(fd, buf.data(), buf.size(), 0);
            if (n <= 0)
                break;
            if (!first_byte)
                first_byte = ms_since(t1);
            got.insert(got.end(), buf.begin(), buf.begin() + n);
        }
        tx.join();
        ::close(fd);
        double secs = ms_since(t1) / 1000.0;
        bool ok = got == data;
        std::printf("%s: sent %zu, received %zu, first byte %.0f ms, %.2f MB/s\n",
                    ok ? "PASS" : "FAIL", data.size(), got.size(), first_byte.value_or(-1),
                    static_cast<double>(got.size()) / 1e6 / std::max(secs, 1e-3));
        return ok ? EXIT_OK : EXIT_FAIL;
    }

    int cmd_tcp_get(lokinet::Lokinet& net, std::vector<std::string> a)
    {
        auto host = take_opt(a, "--host");
        if (a.size() != 3)
            usage("tcp-get ADDR.loki PORT [--host NAME] PATH");
        auto port = static_cast<uint16_t>(to_long(a[1], "port"));
        lokinet::tunnel_info ti;
        try
        {
            ti = net.establish_tcp_blocking(a[0], port);
        }
        catch (const std::exception& e)
        {
            std::printf("tcp tunnel failed: %s\n", e.what());
            return EXIT_FAIL;
        }
        int fd = tcp_connect_local(ti.local_port);
        if (fd < 0)
            return EXIT_FAIL;
        auto t0 = clk::now();
        std::string req = "GET " + a[2] + " HTTP/1.0\r\nHost: " + host.value_or(a[0]) + "\r\nConnection: close\r\n\r\n";
        ::send(fd, req.data(), req.size(), MSG_NOSIGNAL);
        std::string resp;
        char buf[16384];
        while (true)
        {
            auto n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            resp.append(buf, static_cast<size_t>(n));
        }
        ::close(fd);
        auto eol = resp.find("\r\n");
        std::printf("%s (%zu bytes, %.0f ms)\n",
                    eol == std::string::npos ? "no response" : resp.substr(0, eol).c_str(), resp.size(), ms_since(t0));
        return resp.starts_with("HTTP/") ? EXIT_OK : EXIT_FAIL;
    }
#endif

}  // namespace

int main(int argc, char** argv)
{
    std::signal(SIGPIPE, SIG_IGN);
    auto o = parse(argc, argv);
    auto deadline = clk::now() + std::chrono::seconds{o.timeout_s};

    TempDir dd;
    if (o.data_dir)
    {
        dd.path = *o.data_dir;
        std::filesystem::create_directories(dd.path);
    }
    else
    {
        char tmpl[] = "/tmp/lokinet-probe-XXXXXX";
        if (!::mkdtemp(tmpl))
        {
            std::perror("mkdtemp");
            return EXIT_FAIL;
        }
        dd.path = tmpl;
        dd.owned = true;
    }

    auto cmd = o.args[0];
    std::vector<std::string> rest{o.args.begin() + 1, o.args.end()};
    if (cmd != "connect" && cmd != "udp-echo" && cmd != "hold"
#ifdef LOKINET_HAVE_TCP
        && cmd != "tcp-echo" && cmd != "tcp-get"
#endif
    )
        usage(("unknown subcommand " + cmd).c_str());

    auto t0 = clk::now();
    std::unique_ptr<lokinet::Lokinet> net;
    try
    {
        net = start(o, dd.path);
    }
    catch (const std::exception& e)
    {
        std::printf("start failed: %s\n", e.what());
        return EXIT_FAIL;
    }

    if (!wait_connected(*net, deadline))
    {
        std::printf("timeout: not connected after %d s\n", o.timeout_s);
        return EXIT_TIMEOUT;
    }
    std::printf("connected in %.0f ms\n", ms_since(t0));
    std::fflush(stdout);

    int rc = EXIT_OK;
    if (cmd == "udp-echo")
        rc = cmd_udp_echo(*net, rest, deadline);
#ifdef LOKINET_HAVE_TCP
    else if (cmd == "tcp-echo")
        rc = cmd_tcp_echo(*net, rest);
    else if (cmd == "tcp-get")
        rc = cmd_tcp_get(*net, rest);
#endif
    else if (cmd == "hold")
    {
        if (rest.size() != 1)
            usage("hold SECONDS");
        auto secs = to_long(rest[0], "seconds");
        std::atomic<int> disconnects{0};
        net->on_disconnected([&] { disconnects++; std::printf("disconnected\n"); }, true);
        net->on_connected([] { std::printf("reconnected\n"); }, true);
        auto end = clk::now() + std::chrono::seconds{secs};
        while (clk::now() < end)
        {
            std::this_thread::sleep_for(std::min<clk::duration>(10s, end - clk::now()));
            std::printf("t=%.0fs disconnects=%d\n", ms_since(t0) / 1000.0, disconnects.load());
            std::fflush(stdout);
        }
    }
    std::fflush(stdout);
    return rc;
}
