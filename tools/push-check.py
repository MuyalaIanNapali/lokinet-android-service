#!/usr/bin/env python3
"""Plan R12: do server pushes still reach an idle client after its paths rotate?

    python3 -I tools/push-check.py HELPER SNAPP.loki DATADIR [N] [EVERY_S] [PORT]

Opens a tunnel to the SNApp's WebSocket echo (default 18082), asks it to push N text frames, one every
EVERY_S seconds ("push N S"; default 30 x 60 s = 30 min, longer than a client path's ~10 min life),
then sends nothing more and counts what arrives.  Run it with LOKINET_PUBLISH_INTROSET=0 in the
environment to test a client that does not publish its introset.  Prints RESULT PASS if every push
arrived, else RESULT FAIL with the count and the longest gap.
"""
import base64, json, os, socket, struct, subprocess, sys, threading, time

helper, addr, dd = sys.argv[1:4]
n = int(sys.argv[4]) if len(sys.argv) > 4 else 30
every = float(sys.argv[5]) if len(sys.argv) > 5 else 60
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
for attempt in range(3):
    try:
        c = socket.create_connection(("127.0.0.1", lp), 30)
        c.settimeout(60)
        key = base64.b64encode(os.urandom(16))
        c.sendall(b"GET / HTTP/1.1\r\nHost: snapp\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  b"Sec-WebSocket-Key: " + key + b"\r\nSec-WebSocket-Version: 13\r\n\r\n")
        r = b""
        while b"\r\n\r\n" not in r:
            d = c.recv(4096)
            if not d: raise ConnectionError("closed during handshake")
            r += d
        if r.startswith(b"HTTP/1.1 101"): break
    except Exception as e:
        print("handshake retry:", e, flush=True); time.sleep(5)
else:
    finish(False, "no handshake")
msg = b"push %d %g" % (n, every)
m = os.urandom(4)
c.sendall(bytes([0x81, 0x80 | len(msg)]) + m + bytes(x ^ m[i % 4] for i, x in enumerate(msg)))
t0 = time.time(); last = t0; got = 0; gap = 0.0
c.settimeout(every * 3 + 60)
deadline = t0 + n * every + 180
while got < n and time.time() < deadline:
    try:
        b0, b1 = recv_exact(c, 2)
        k = b1 & 0x7F
        if k == 126: k = struct.unpack(">H", recv_exact(c, 2))[0]
        data = recv_exact(c, k)
    except Exception as e:
        print("receive stopped: %s" % e, flush=True); break
    now = time.time(); gap = max(gap, now - last); last = now; got += 1
    if got % 5 == 0: print("%s %d/%d pushes, longest gap %.0f s" % (time.strftime("%H:%M:%S"), got, n, gap), flush=True)
finish(got == n, "%d/%d pushes in %.0f s, longest gap %.0f s (expected %.0f)" % (got, n, time.time() - t0, gap, every))
