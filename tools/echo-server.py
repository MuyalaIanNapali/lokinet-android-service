#!/usr/bin/env python3
"""UDP and TCP echo server used as the remote side of Lokinet tunnel tests.

    echo-server.py [--udp PORT] [--tcp PORT] [--ws PORT] [--bind ADDR]

UDP datagrams are sent straight back to their source.  TCP bytes are echoed until the peer
half-closes, then the server half-closes.  --ws is a minimal RFC 6455 WebSocket echo (text and
binary frames echoed, ping answered with pong, close answered with close); it ignores the path
and does no extensions.  No dependencies beyond the standard library.
"""
import argparse
import base64
import hashlib
import socket
import struct
import time
import sys
import threading


def udp_loop(addr, port):
    s = socket.socket(socket.AF_INET6 if ":" in addr else socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((addr, port))
    print(f"udp echo on {addr}:{port}", flush=True)
    while True:
        data, peer = s.recvfrom(65536)
        s.sendto(data, peer)


def tcp_client(c):
    with c:
        while True:
            data = c.recv(65536)
            if not data:
                break
            c.sendall(data)
        try:
            c.shutdown(socket.SHUT_WR)
        except OSError:
            pass


WS_GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def recv_exact(c, n):
    b = b""
    while len(b) < n:
        d = c.recv(n - len(b))
        if not d:
            raise ConnectionError("eof")
        b += d
    return b


def ws_send(c, opcode, payload):
    n = len(payload)
    hdr = bytes([0x80 | opcode])
    if n < 126:
        hdr += bytes([n])
    elif n < 65536:
        hdr += bytes([126]) + struct.pack(">H", n)
    else:
        hdr += bytes([127]) + struct.pack(">Q", n)
    c.sendall(hdr + payload)


def ws_client(c):
    with c:
        try:
            req = b""
            while b"\r\n\r\n" not in req:
                d = c.recv(4096)
                if not d:
                    return
                req += d
                if len(req) > 16384:
                    return
            key = None
            for line in req.split(b"\r\n"):
                if line.lower().startswith(b"sec-websocket-key:"):
                    key = line.split(b":", 1)[1].strip()
            if not key:
                c.sendall(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
                return
            accept = base64.b64encode(hashlib.sha1(key + WS_GUID).digest())
            c.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                      b"Sec-WebSocket-Accept: " + accept + b"\r\n\r\n")
            while True:
                b0, b1 = recv_exact(c, 2)
                opcode, n = b0 & 0x0F, b1 & 0x7F
                if n == 126:
                    n = struct.unpack(">H", recv_exact(c, 2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", recv_exact(c, 8))[0]
                mask = recv_exact(c, 4) if b1 & 0x80 else b"\0\0\0\0"
                data = bytes(x ^ mask[i % 4] for i, x in enumerate(recv_exact(c, n)))
                if opcode == 0x8:  # close
                    ws_send(c, 0x8, data[:2])
                    return
                if opcode == 0x9:  # ping
                    ws_send(c, 0xA, data)
                elif opcode == 0x1 and data.startswith(b"push "):
                    # "push N S": send N text frames, one every S seconds, while the client stays
                    # silent (plan R12: server-initiated traffic to an idle client)
                    try:
                        _, n, every = data.split()
                        n, every = int(n), float(every)
                    except ValueError:
                        ws_send(c, 0x1, b"bad push")
                        continue

                    def pusher(c=c, n=n, every=every):
                        for i in range(n):
                            time.sleep(every)
                            try:
                                ws_send(c, 0x1, b"pushed %d %d" % (i, int(time.time())))
                            except OSError:
                                return

                    threading.Thread(target=pusher, daemon=True).start()
                elif opcode in (0x1, 0x2):
                    ws_send(c, opcode, data)
        except (ConnectionError, OSError):
            return


def ws_loop(addr, port):
    s = socket.socket(socket.AF_INET6 if ":" in addr else socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((addr, port))
    s.listen(256)
    print(f"websocket echo on {addr}:{port}", flush=True)
    while True:
        c, _ = s.accept()
        threading.Thread(target=ws_client, args=(c,), daemon=True).start()


def tcp_loop(addr, port):
    s = socket.socket(socket.AF_INET6 if ":" in addr else socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((addr, port))
    s.listen(256)
    print(f"tcp echo on {addr}:{port}", flush=True)
    while True:
        c, _ = s.accept()
        threading.Thread(target=tcp_client, args=(c,), daemon=True).start()


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--udp", type=int)
    p.add_argument("--tcp", type=int)
    p.add_argument("--ws", type=int)
    p.add_argument("--bind", default="0.0.0.0")
    a = p.parse_args()
    if not a.udp and not a.tcp and not a.ws:
        p.error("give --udp, --tcp and/or --ws")
    threads = []
    if a.udp:
        threads.append(threading.Thread(target=udp_loop, args=(a.bind, a.udp), daemon=True))
    if a.tcp:
        threads.append(threading.Thread(target=tcp_loop, args=(a.bind, a.tcp), daemon=True))
    if a.ws:
        threads.append(threading.Thread(target=ws_loop, args=(a.bind, a.ws), daemon=True))
    for t in threads:
        t.start()
    try:
        for t in threads:
            t.join()
    except KeyboardInterrupt:
        sys.exit(0)


if __name__ == "__main__":
    main()
