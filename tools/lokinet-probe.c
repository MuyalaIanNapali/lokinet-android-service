// lokinet-probe: command-line client for manual and scripted checks of the embedded liblokinet
// (Lokinet 0.9.16 C API, include/lokinet.h).  Uses only the public API, so it also documents it.
//
//   lokinet-probe [opts] connect
//   lokinet-probe [opts] serve PORT[,PORT...] SECONDS
//   lokinet-probe [opts] get ADDR.loki:PORT PATH [--count N] [--reuse]
//   lokinet-probe [opts] echo ADDR.loki:PORT [--bytes N] [--half-close]
//   lokinet-probe [opts] udp-serve PORT SECONDS
//   lokinet-probe [opts] udp-echo ADDR.loki:PORT [--count N] [--size B] [--interval MS]
//
// Options: --ready-timeout SEC (240)  --log-level LEVEL (info)  --netid ID  --bootstrap FILE
//          --data-dir DIR (persist node DB: warm start)  --keyfile FILE (stable address; tests only)
// Exit codes: 0 ok, 1 failure, 2 not ready in time, 64 usage.
//
// Machine-readable result lines start with an upper-case keyword (READY, SERVING, GET, ECHO,
// UDP, RESULT) so tools/pair-test.sh can grep them; everything else is informational.

#define _GNU_SOURCE
#include <lokinet.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum
{
    EXIT_OK = 0,
    EXIT_FAIL = 1,
    EXIT_NOTREADY = 2,
    EXIT_USAGE = 64
};

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void out(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static void usage(const char* msg)
{
    if (msg)
        fprintf(stderr, "error: %s\n\n", msg);
    fprintf(stderr,
            "usage: lokinet-probe [--ready-timeout SEC] [--log-level LEVEL] [--netid ID] [--bootstrap FILE]\n"
            "                     [--data-dir DIR] [--keyfile FILE] [--hops N] [--connections N]\n"
            "                     SUBCOMMAND ...\n"
            "  connect\n"
            "  serve PORT[,PORT...] SECONDS\n"
            "  get ADDR.loki:PORT PATH [--count N] [--reuse]\n"
            "  echo ADDR.loki:PORT [--bytes N] [--half-close]\n"
            "  udp-serve PORT SECONDS\n"
            "  udp-echo ADDR.loki:PORT [--count N] [--size BYTES] [--interval MS]\n");
    exit(EXIT_USAGE);
}

static void logger(const char* msg, void* ctx)
{
    (void)ctx;
    fputs(msg, stderr);
    size_t n = strlen(msg);
    if (n == 0 || msg[n - 1] != '\n')
        fputc('\n', stderr);
}

// Splits "host:port"; returns 0 on success.
static int split_hostport(const char* s, char* host, size_t hostlen, uint16_t* port)
{
    const char* c = strrchr(s, ':');
    if (!c || c == s)
        return -1;
    size_t n = (size_t)(c - s);
    if (n >= hostlen)
        return -1;
    memcpy(host, s, n);
    host[n] = 0;
    long p = strtol(c + 1, NULL, 10);
    if (p <= 0 || p > 65535)
        return -1;
    *port = (uint16_t)p;
    return 0;
}

static int read_file(const char* path, char** data, size_t* len)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *data = malloc((size_t)n);
    *len = fread(*data, 1, (size_t)n, f);
    fclose(f);
    return 0;
}

// ------------------------------------------------------------------------------------------------
// TCP helpers

static int tcp_connect(const char* ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    struct timeval tv = {60, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr*)&a, sizeof(a)) != 0)
    {
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

static int open_tunnel(struct lokinet_context* ctx, const char* remote, struct lokinet_stream_result* res)
{
    memset(res, 0, sizeof(*res));
    double t = now_ms();
    lokinet_outbound_stream(res, remote, NULL, ctx);
    if (res->error)
    {
        out("TUNNEL FAIL %s %s (%.0f ms)\n", remote, strerror(res->error), now_ms() - t);
        return -1;
    }
    out("TUNNEL OK %s -> %s:%d id=%d (%.0f ms)\n", remote, res->local_address, res->local_port, res->stream_id,
        now_ms() - t);
    return 0;
}

// One HTTP/1.0 GET through an open tunnel.  Reports time to first byte and time to EOF separately,
// so a close that never arrives (finding G1) is visible as a large gap / timeout.
static int http_get(const struct lokinet_stream_result* res, const char* host, const char* path, int idx)
{
    int fd = tcp_connect(res->local_address, res->local_port);
    if (fd < 0)
    {
        out("GET %d FAIL connect: %s\n", idx, strerror(errno));
        return -1;
    }
    char req[1024];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    double t0 = now_ms();
    if (send(fd, req, (size_t)n, MSG_NOSIGNAL) != n)
    {
        out("GET %d FAIL send: %s\n", idx, strerror(errno));
        close(fd);
        return -1;
    }
    char buf[65536];
    size_t total = 0;
    double first = -1;
    char status[128] = "";
    int timed_out = 0;
    for (;;)
    {
        ssize_t r = recv(fd, buf, sizeof(buf), 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            timed_out = 1;
            break;
        }
        if (r <= 0)
            break;
        if (first < 0)
        {
            first = now_ms() - t0;
            size_t k = 0;
            while (k < (size_t)r && k < sizeof(status) - 1 && buf[k] != '\r' && buf[k] != '\n')
                k++;
            memcpy(status, buf, k);
            status[k] = 0;
        }
        total += (size_t)r;
    }
    double eof = now_ms() - t0;
    close(fd);
    int ok = total > 0 && strncmp(status, "HTTP/1.", 7) == 0 && !timed_out;
    out("GET %d %s status=\"%s\" bytes=%zu first_byte_ms=%.0f eof_ms=%.0f%s\n",
        idx, ok ? "OK" : "FAIL", status, total, first, eof, timed_out ? " (EOF never arrived: read timeout)" : "");
    return ok ? 0 : -1;
}

struct echo_tx
{
    int fd;
    const unsigned char* data;
    size_t len;
    int half_close;
};

static void* echo_sender(void* p)
{
    struct echo_tx* tx = p;
    size_t off = 0;
    while (off < tx->len)
    {
        size_t chunk = tx->len - off < 65536 ? tx->len - off : 65536;
        ssize_t r = send(tx->fd, tx->data + off, chunk, MSG_NOSIGNAL);
        if (r <= 0)
            break;
        off += (size_t)r;
    }
    if (tx->half_close)
        shutdown(tx->fd, SHUT_WR);
    return NULL;
}

// Sends N bytes to a TCP echo service through the tunnel and checks they come back.
static int tcp_echo(const struct lokinet_stream_result* res, size_t len, int half_close)
{
    int fd = tcp_connect(res->local_address, res->local_port);
    if (fd < 0)
    {
        out("ECHO FAIL connect: %s\n", strerror(errno));
        return -1;
    }
    unsigned char* data = malloc(len);
    uint64_t x = 88172645463325252ull;
    for (size_t i = 0; i < len; i++)
    {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        data[i] = (unsigned char)x;
    }
    double t0 = now_ms();
    pthread_t th;
    struct echo_tx tx = {fd, data, len, half_close};
    pthread_create(&th, NULL, echo_sender, &tx);
    unsigned char* got = malloc(len);
    size_t have = 0;
    int timed_out = 0;
    while (have < len || half_close)
    {
        unsigned char buf[65536];
        ssize_t r = recv(fd, buf, sizeof(buf), 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            timed_out = 1;
            break;
        }
        if (r <= 0)
            break;
        size_t take = (size_t)r;
        if (have + take > len)
            take = len - have;
        memcpy(got + have, buf, take);
        have += take;
    }
    pthread_join(th, NULL);
    double secs = (now_ms() - t0) / 1000.0;
    close(fd);
    int ok = have == len && memcmp(got, data, len) == 0 && !timed_out;
    out("ECHO %s bytes=%zu/%zu half_close=%d secs=%.2f MB/s=%.2f%s\n", ok ? "OK" : "FAIL", have, len, half_close,
        secs, (double)have / 1e6 / (secs > 0.001 ? secs : 0.001), timed_out ? " (read timeout)" : "");
    free(data);
    free(got);
    return ok ? 0 : -1;
}

// ------------------------------------------------------------------------------------------------
// UDP

struct udp_state
{
    struct lokinet_context* ctx;
    struct lokinet_udp_flowinfo remote;  // client side: the flow we send on
    int echo;                            // server side: bounce packets back
    pthread_mutex_t lock;
    double* sent_at;
    long count;
    double* rtts;
    long nrtt;
};

static int udp_accept(void* user, const struct lokinet_udp_flowinfo* remote, void** flowdata, int* timeout)
{
    *flowdata = user;
    *timeout = 60;
    out("UDP flow from %s:%u\n", remote->remote_host, remote->remote_port);
    return 0;
}

static void udp_recv(const struct lokinet_udp_flowinfo* remote, const char* pkt, size_t len, void* flowdata)
{
    struct udp_state* st = flowdata;
    if (st->echo)
    {
        lokinet_udp_flow_send(remote, pkt, len, st->ctx);
        return;
    }
    if (len < 8)
        return;
    uint64_t seq;
    memcpy(&seq, pkt, 8);
    pthread_mutex_lock(&st->lock);
    if ((long)seq < st->count && st->sent_at[seq] > 0)
    {
        st->rtts[st->nrtt++] = now_ms() - st->sent_at[seq];
        st->sent_at[seq] = -1;  // count each sequence number once
    }
    pthread_mutex_unlock(&st->lock);
}

static void udp_timeout(const struct lokinet_udp_flowinfo* remote, void* flowdata)
{
    (void)flowdata;
    out("UDP flow timeout %s:%u\n", remote->remote_host, remote->remote_port);
}

static void udp_create_flow(void* user, void** flowdata, int* timeout)
{
    *flowdata = user;
    *timeout = 60;
}

static int cmp_double(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

// ------------------------------------------------------------------------------------------------

static long opt_long(int* argc, char** argv, const char* name, long def)
{
    for (int i = 0; i < *argc; i++)
        if (strcmp(argv[i], name) == 0)
        {
            if (i + 1 >= *argc)
                usage("missing option value");
            long v = strtol(argv[i + 1], NULL, 10);
            memmove(argv + i, argv + i + 2, (size_t)(*argc - i - 2) * sizeof(char*));
            *argc -= 2;
            return v;
        }
    return def;
}

static int opt_flag(int* argc, char** argv, const char* name)
{
    for (int i = 0; i < *argc; i++)
        if (strcmp(argv[i], name) == 0)
        {
            memmove(argv + i, argv + i + 1, (size_t)(*argc - i - 1) * sizeof(char*));
            *argc -= 1;
            return 1;
        }
    return 0;
}

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    int ready_timeout = 240;
    const char* log_level = "info";
    const char* netid = NULL;
    const char* bootstraps[16];
    int nboot = 0;
    const char* data_dir = NULL;
    const char* keyfile = NULL;
    int hops = 0;
    int conn_min = 0, conn_max = 0;

    int i = 1;
    for (; i < argc && strncmp(argv[i], "--", 2) == 0; i++)
    {
        if (i + 1 >= argc)
            usage("missing option value");
        if (strcmp(argv[i], "--ready-timeout") == 0)
            ready_timeout = atoi(argv[++i]);
        else if (strcmp(argv[i], "--log-level") == 0)
            log_level = argv[++i];
        else if (strcmp(argv[i], "--netid") == 0)
            netid = argv[++i];
        else if (strcmp(argv[i], "--bootstrap") == 0 && nboot < 16)
            bootstraps[nboot++] = argv[++i];
        else if (strcmp(argv[i], "--data-dir") == 0)
            data_dir = argv[++i];
        else if (strcmp(argv[i], "--keyfile") == 0)
            keyfile = argv[++i];
        else if (strcmp(argv[i], "--hops") == 0)
            hops = atoi(argv[++i]);
        else if (strcmp(argv[i], "--connections") == 0)
        {
            conn_min = atoi(argv[++i]);
            conn_max = conn_min + conn_min / 2 > 6 ? conn_min + conn_min / 2 : 6;
        }
        else
            usage("unknown option");
    }
    if (i >= argc)
        usage(NULL);
    const char* cmd = argv[i++];
    int sargc = argc - i;
    char** sargv = argv + i;

    lokinet_set_logger(logger, NULL);
    lokinet_log_level(log_level);
    if (netid)
        lokinet_set_netid(netid);

    double t0 = now_ms();
    struct lokinet_context* ctx = lokinet_context_new();
    for (int b = 0; b < nboot; b++)
    {
        char* data;
        size_t len;
        if (read_file(bootstraps[b], &data, &len) != 0 || lokinet_add_bootstrap_rc(data, len, ctx) != 0)
        {
            out("RESULT FAIL bootstrap file %s\n", bootstraps[b]);
            return EXIT_FAIL;
        }
        free(data);
    }
    if (data_dir && lokinet_set_data_dir(data_dir, ctx) != 0)
    {
        out("RESULT FAIL data dir %s\n", data_dir);
        return EXIT_FAIL;
    }
    if (hops && lokinet_set_path_hops(hops, ctx) != 0)
    {
        out("RESULT FAIL hops %d\n", hops);
        return EXIT_FAIL;
    }
    if (conn_min && lokinet_set_router_connections(conn_min, conn_max, ctx) != 0)
    {
        out("RESULT FAIL connections %d/%d\n", conn_min, conn_max);
        return EXIT_FAIL;
    }
    if (keyfile && lokinet_set_keyfile(keyfile, ctx) != 0)
    {
        out("RESULT FAIL keyfile %s\n", keyfile);
        return EXIT_FAIL;
    }
    // A serving instance must be found by its address, so it publishes its introset (the embedded
    // library no longer does by default, R12).  An explicit LOKINET_PUBLISH_INTROSET wins.
    if (strcmp(cmd, "serve") == 0 || strcmp(cmd, "udp-serve") == 0)
        setenv("LOKINET_PUBLISH_INTROSET", "1", 0);
    if (lokinet_context_start(ctx) != 0)
    {
        out("RESULT FAIL start\n");
        return EXIT_FAIL;
    }
    int ready = -1;
    for (int waited = 0; waited < ready_timeout * 1000 && ready != 0; waited += 5000)
        ready = lokinet_wait_for_ready(5000, ctx);
    if (ready != 0)
    {
        out("NOTREADY after %d s (status %d)\n", ready_timeout, lokinet_status(ctx));
        lokinet_context_free(ctx);
        return EXIT_NOTREADY;
    }
    char* addr = lokinet_address(ctx);
    out("READY %.0f ms %s\n", now_ms() - t0, addr ? addr : "?");
    free(addr);

    int rc = EXIT_OK;
    if (strcmp(cmd, "connect") == 0)
    {
    }
    else if (strcmp(cmd, "serve") == 0)
    {
        if (sargc != 2)
            usage("serve PORT[,PORT...] SECONDS");
        char ports[256];
        snprintf(ports, sizeof(ports), "%s", sargv[0]);
        for (char* p = strtok(ports, ","); p; p = strtok(NULL, ","))
        {
            int id = lokinet_inbound_stream((uint16_t)atoi(p), ctx);
            out("SERVING tcp %s id=%d\n", p, id);
        }
        sleep((unsigned)atoi(sargv[1]));
    }
    else if (strcmp(cmd, "get") == 0 || strcmp(cmd, "echo") == 0)
    {
        int is_get = strcmp(cmd, "get") == 0;
        long count = opt_long(&sargc, sargv, "--count", 1);
        int reuse = opt_flag(&sargc, sargv, "--reuse");
        long bytes = opt_long(&sargc, sargv, "--bytes", 4096);
        int half_close = opt_flag(&sargc, sargv, "--half-close");
        if (sargc != (is_get ? 2 : 1))
            usage(is_get ? "get ADDR.loki:PORT PATH [--count N] [--reuse]" : "echo ADDR.loki:PORT [--bytes N] [--half-close]");
        char host[256];
        uint16_t port;
        if (split_hostport(sargv[0], host, sizeof(host), &port) != 0)
            usage("bad ADDR:PORT");
        struct lokinet_stream_result res;
        int failures = 0;
        int have_tunnel = 0;
        for (long k = 0; k < count; k++)
        {
            if (!have_tunnel || !reuse)
            {
                if (have_tunnel)
                    lokinet_close_stream(res.stream_id, ctx);
                if (open_tunnel(ctx, sargv[0], &res) != 0)
                {
                    failures++;
                    have_tunnel = 0;
                    continue;
                }
                have_tunnel = 1;
            }
            int r = is_get ? http_get(&res, host, sargv[1], (int)k) : tcp_echo(&res, (size_t)bytes, half_close);
            if (r != 0)
                failures++;
        }
        if (have_tunnel)
            lokinet_close_stream(res.stream_id, ctx);
        out("RESULT %s %s %ld/%ld ok\n", failures ? "FAIL" : "OK", cmd, count - failures, count);
        rc = failures ? EXIT_FAIL : EXIT_OK;
    }
    else if (strcmp(cmd, "udp-serve") == 0)
    {
        if (sargc != 2)
            usage("udp-serve PORT SECONDS");
        static struct udp_state st;
        memset(&st, 0, sizeof(st));
        st.ctx = ctx;
        st.echo = 1;
        pthread_mutex_init(&st.lock, NULL);
        struct lokinet_udp_bind_result br = {0};
        int err = lokinet_udp_bind((uint16_t)atoi(sargv[0]), udp_accept, udp_recv, udp_timeout, &st, &br, ctx);
        if (err)
        {
            out("RESULT FAIL udp bind: %s\n", strerror(err));
            rc = EXIT_FAIL;
        }
        else
        {
            out("SERVING udp %s socket=%d\n", sargv[0], br.socket_id);
            sleep((unsigned)atoi(sargv[1]));
        }
    }
    else if (strcmp(cmd, "udp-echo") == 0)
    {
        long count = opt_long(&sargc, sargv, "--count", 50);
        long size = opt_long(&sargc, sargv, "--size", 160);
        long interval = opt_long(&sargc, sargv, "--interval", 20);
        if (sargc != 1 || size < 8 || size > 60000 || count < 1)
            usage("udp-echo ADDR.loki:PORT [--count N] [--size >=8] [--interval MS]");
        static struct udp_state st;
        memset(&st, 0, sizeof(st));
        st.ctx = ctx;
        pthread_mutex_init(&st.lock, NULL);
        st.count = count;
        st.sent_at = calloc((size_t)count, sizeof(double));
        st.rtts = calloc((size_t)count, sizeof(double));
        uint16_t port;
        if (split_hostport(sargv[0], st.remote.remote_host, sizeof(st.remote.remote_host), &port) != 0)
            usage("bad ADDR:PORT");
        st.remote.remote_port = port;
        // Bind a local "exposed" port so replies have somewhere to land (as upstream's udptest).
        struct lokinet_udp_bind_result br = {0};
        int err = lokinet_udp_bind(port, udp_accept, udp_recv, udp_timeout, &st, &br, ctx);
        if (err)
        {
            out("RESULT FAIL udp bind: %s\n", strerror(err));
            lokinet_context_free(ctx);  // stop Lokinet's threads before exit() runs destructors
            return EXIT_FAIL;
        }
        st.remote.socket_id = br.socket_id;
        double te = now_ms();
        while ((err = lokinet_udp_establish(udp_create_flow, &st, &st.remote, ctx)) != 0)
        {
            if (now_ms() - te > 60000)
            {
                out("RESULT FAIL udp establish: %s\n", strerror(err));
                lokinet_udp_close(br.socket_id, ctx);
                lokinet_context_free(ctx);  // stop Lokinet's threads before exit() runs destructors
                return EXIT_FAIL;
            }
            usleep(100000);
        }
        out("UDP established %s:%u in %.0f ms\n", st.remote.remote_host, port, now_ms() - te);
        char* pkt = calloc(1, (size_t)size);
        long send_errors = 0;
        for (uint64_t seq = 0; seq < (uint64_t)count; seq++)
        {
            memcpy(pkt, &seq, 8);
            pthread_mutex_lock(&st.lock);
            st.sent_at[seq] = now_ms();
            pthread_mutex_unlock(&st.lock);
            if (lokinet_udp_flow_send(&st.remote, pkt, (size_t)size, ctx) != 0)
                send_errors++;
            usleep((useconds_t)interval * 1000);
        }
        sleep(3);
        pthread_mutex_lock(&st.lock);
        long n = st.nrtt;
        qsort(st.rtts, (size_t)n, sizeof(double), cmp_double);
        double jitter = 0;  // computed on sorted values would be wrong; report spread instead
        (void)jitter;
        if (n)
            out("UDP RESULT received=%ld/%ld loss=%.1f%% send_errors=%ld rtt_ms min=%.1f median=%.1f p95=%.1f max=%.1f\n",
                n, count, 100.0 * (double)(count - n) / (double)count, send_errors, st.rtts[0], st.rtts[n / 2],
                st.rtts[(long)(0.95 * (double)(n - 1))], st.rtts[n - 1]);
        else
            out("UDP RESULT received=0/%ld loss=100%% send_errors=%ld\n", count, send_errors);
        pthread_mutex_unlock(&st.lock);
        lokinet_udp_close(br.socket_id, ctx);
        free(pkt);
        rc = n > 0 ? EXIT_OK : EXIT_FAIL;
    }
    else
        usage("unknown subcommand");

    lokinet_context_free(ctx);
    return rc;
}
