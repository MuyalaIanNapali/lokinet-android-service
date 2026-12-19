#!/usr/bin/env python3
"""Phase 6 host check 6 (plan §6.9 R4): WebSocket echo through the helper's TCP tunnel.

    python3 -I tools/ws-check.py HELPER SNAPP.loki DATADIR [IDLE_S] [N] [PORT]

Opens a tunnel to the SNApp's WebSocket echo (default port 18082), does the handshake, sends N
(default 1000) text messages (50 in flight) and checks every echo in order, leaves the socket idle for IDLE_S
seconds (default 300; nothing sent, no pings), then sends N more on the same connection.
Pass: no disconnect, all 2N echoes correct.  Prints RESULT PASS/FAIL.
"""
import base64, json, os, socket, struct, subprocess, sys, threading, time

helper, addr, dd = sys.argv[1:4]
idle_s = float(sys.argv[4]) if len(sys.argv) > 4 else 300
n = int(sys.argv[5]) if len(sys.argv) > 5 else 1000
port = int(sys.argv[6]) if len(sys.argv) > 6 else 18082
os.makedirs(dd, exist_ok=True)
p = subprocess.Popen([helper, "--data-dir", dd], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=open(os.path.join(dd, "helper.log"), "w"), text=True)
ready = threading.Event(); rep = {}
def rd():
    for line in p.stdout:
        m = json.loads(line)
        if m.get("ev") == "state" and m.get("value") == "ready": ready.set()
        if m.get("id") is not None: rep[m["id"]] = m
threading.Thread(target=rd, daemon=True).start()
def finish(ok, msg):
    print(("RESULT PASS " if ok else "RESULT FAIL ") + msg, flush=True)
    try: p.stdin.close(); p.wait(10)
    except Exception: p.kill()
    sys.exit(0 if ok else 1)
if not ready.wait(300): finish(False, "helper never ready")
p.stdin.write(json.dumps({"id": 1, "op": "tcp", "host": addr, "port": port}) + "\n"); p.stdin.flush()
t = time.time()
while 1 not in rep and time.time() - t < 120: time.sleep(0.1)
if not rep.get(1, {}).get("ok"): finish(False, "tunnel: %s" % rep.get(1))
lp = rep[1]["local_port"]

def recv_exact(c, k):
    b = b""
    while len(b) < k:
        d = c.recv(k - len(b))
        if not d: raise ConnectionError("connection closed")
        b += d
    return b
def send(c, data, op=1):
    m = os.urandom(4); k = len(data)
    hdr = bytes([0x80 | op]) + (bytes([0x80 | k]) if k < 126 else bytes([0x80 | 126]) + struct.pack(">H", k))
    c.sendall(hdr + m + bytes(x ^ m[i % 4] for i, x in enumerate(data)))
def recv(c):
    b0, b1 = recv_exact(c, 2); k = b1 & 0x7F
    if k == 126: k = struct.unpack(">H", recv_exact(c, 2))[0]
    elif k == 127: k = struct.unpack(">Q", recv_exact(c, 8))[0]
    return b0 & 0x0F, recv_exact(c, k)

for attempt in range(3):
    try:
        c = socket.create_connection(("127.0.0.1", lp), 30); c.settimeout(60)
        key = base64.b64encode(os.urandom(16))
        c.sendall(b"GET / HTTP/1.1\r\nHost: " + addr.encode() + b"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  b"Sec-WebSocket-Key: " + key + b"\r\nSec-WebSocket-Version: 13\r\n\r\n")
        resp = b""
        while b"\r\n\r\n" not in resp:
            d = c.recv(4096)
            if not d: raise ConnectionError("closed during handshake")
            resp += d
        if not resp.startswith(b"HTTP/1.1 101"): finish(False, "handshake: %r" % resp[:80])
        break
    except Exception as e:
        print("handshake retry:", e, flush=True); time.sleep(5)
else:
    finish(False, "no handshake")

WINDOW = 50  # messages in flight: one at a time would take N round trips (~0.8 s each over 4+4 hops)

def burst(tag):
    t0 = time.time()
    sent = []
    i = 0
    while i < n or sent:
        while i < n and len(sent) < WINDOW:
            msg = ("%s-%d-" % (tag, i)).encode() + os.urandom(16).hex().encode()
            send(c, msg); sent.append(msg); i += 1
        op, data = recv(c)
        want = sent.pop(0)
        if op != 1 or data != want:
            finish(False, "%s message %d: wrong or out-of-order echo (op %d)" % (tag, i - len(sent) - 1, op))
    return time.time() - t0
try:
    d1 = burst("a"); print("burst 1: %d echoes in %.1f s (%.0f ms each)" % (n, d1, 1000 * d1 / n), flush=True)
    time.sleep(idle_s)
    d2 = burst("b"); print("after %.0f s idle, burst 2: %d echoes in %.1f s" % (idle_s, n, d2), flush=True)
    send(c, b"\x03\xe8", op=8); op, _ = recv(c)
except Exception as e:
    finish(False, "disconnected: %s" % e)
finish(True, "%d + %d echoes, %.0f s idle in between, no disconnect" % (n, n, idle_s))
