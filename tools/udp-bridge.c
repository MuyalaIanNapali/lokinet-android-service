/* TCP <-> UDP bridge for the on-device soak (tools/soak.py with ADB=1): `adb forward` carries TCP
 * only, and the helper's UDP relay listens on the phone's loopback.
 *
 *   udp-bridge TCP_PORT UDP_PORT     listens on 127.0.0.1:TCP_PORT, talks to 127.0.0.1:UDP_PORT
 *
 * TCP framing, both ways: 2-byte big-endian length, then the datagram.  One client at a time. */
#include <arpa/inet.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int read_all(int fd, void* p, size_t n) {
    char* c = p;
    while (n) {
        ssize_t r = read(fd, c, n);
        if (r <= 0) return -1;
        c += r;
        n -= r;
    }
    return 0;
}

static int write_all(int fd, const void* p, size_t n) {
    const char* c = p;
    while (n) {
        ssize_t r = send(fd, c, n, MSG_NOSIGNAL);
        if (r <= 0) return -1;
        c += r;
        n -= r;
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 3) return fprintf(stderr, "usage: udp-bridge TCP_PORT UDP_PORT\n"), 2;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)}, u = a;
    a.sin_port = htons(atoi(argv[1]));
    u.sin_port = htons(atoi(argv[2]));
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(l, (void*)&a, sizeof a) || listen(l, 1)) return perror("listen"), 1;
    for (;;) {
        int c = accept(l, 0, 0);
        if (c < 0) return perror("accept"), 1;
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (connect(s, (void*)&u, sizeof u)) perror("connect");
        struct pollfd p[2] = {{c, POLLIN, 0}, {s, POLLIN, 0}};
        uint8_t b[2 + 65535];
        while (poll(p, 2, -1) > 0) {
            if (p[0].revents) {
                if (read_all(c, b, 2)) break;
                size_t n = b[0] << 8 | b[1];
                if (read_all(c, b + 2, n)) break;
                send(s, b + 2, n, 0);
            }
            if (p[1].revents) {
                ssize_t n = recv(s, b + 2, 65535, 0);
                if (n < 0) continue; /* ECONNREFUSED etc: cleared by recv */
                b[0] = n >> 8;
                b[1] = n;
                if (write_all(c, b, n + 2)) break;
            }
        }
        close(s);
        close(c);
    }
}
