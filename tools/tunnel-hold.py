#!/usr/bin/env python3
"""Issue D: does a held tunnel drop ("peer silent") with no network change?

    python3 -I tools/tunnel-hold.py HELPER SNAPP.loki OUTDIR [MINUTES] [PORT]
    ADB=1 (with ANDROID_SERIAL set) runs HELPER on the phone; the port is reached via `adb forward`.

Mimics the app: one tunnel to the SNApp's WebSocket echo (default 18082), one WebSocket held open
with a text heartbeat every 30 s (echo expected within 15 s), and in between new short local
connections at random 5-60 s intervals, each sending a plain GET (the echo server answers 400), as
the app's HTTP requests do.  Each new connection on a quiet tunnel starts the liveness probe
(quic/tunnel.cpp probe_if_quiet).

Writes OUTDIR/events.txt (one line per event, local time) and OUTDIR/helper.log (helper stderr,
info level).  Prints a summary with every failure and every helper line about a lost connection.
"""
import base64, json, os, random, socket, struct, subprocess, sys, threading, time

HELPER, SNAPP, OUT = sys.argv[1:4]
MINUTES = float(sys.argv[4]) if len(sys.argv) > 4 else 30
PORT = int(sys.argv[5]) if len(sys.argv) > 5 else 18082
ADB = os.environ.get("ADB") == "1"
DEV = "/data/local/tmp/tunnel-hold"
os.makedirs(OUT, exist_ok=True)
ev = open(os.path.join(OUT, "events.txt"), "w")
lock = threading.Lock()


def log(*a):
    line = time.strftime("%H:%M:%S") + " " + " ".join(str(x) for x in a)
    with lock:
        ev.write(line + "\n"); ev.flush()
    print(line, flush=True)


def adb(*a, check=False):
    return subprocess.run(["adb", *a], capture_output=True, text=True, check=check)


if ADB:
    adb("shell", f"pkill -f '{DEV}/[l]okinet-helper'")
    adb("shell", f"rm -rf {DEV}; mkdir -p {DEV}", check=True)
    adb("push", HELPER, f"{DEV}/lokinet-helper", check=True)
    adb("shell", f"chmod 755 {DEV}/lokinet-helper", check=True)
    cmd = ["adb", "shell", "-T", f"cd {DEV} && exec ./lokinet-helper --data-dir {DEV}/data "
           f"--log-level info 2>{DEV}/helper.log"]
    herr = subprocess.DEVNULL
else:
    data = os.path.join(OUT, "data")
    cmd = [HELPER, "--data-dir", data, "--log-level", "info"]
    herr = open(os.path.join(OUT, "helper.log"), "w")
h = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=herr, text=True, bufsize=1)
ready = threading.Event(); rep = {}


def reader():
    for line in h.stdout:
        try:
            m = json.loads(line)
        except ValueError:
            continue
        if m.get("ev") == "state":
            log("helper state", m.get("value"))
            if m.get("value") == "ready":
                ready.set()
        if m.get("id") is not None:
            rep[m["id"]] = m


threading.Thread(target=reader, daemon=True).start()
t0 = time.time()
if not ready.wait(300):
    log("FAIL never ready"); h.kill(); sys.exit(1)
log("ready after %.1f s" % (time.time() - t0))
h.stdin.write(json.dumps({"id": 1, "op": "tcp", "host": SNAPP, "port": PORT}) + "\n"); h.stdin.flush()
while 1 not in rep:
    time.sleep(0.1)
if not rep[1].get("ok", True) or "local_port" not in rep[1]:
    log("FAIL tcp", rep[1]); h.kill(); sys.exit(1)
lport = rep[1]["local_port"]
if ADB:
    adb("forward", "tcp:28090", f"tcp:{lport}", check=True)
    lport = 28090
log("tunnel local port", lport)

stats = {"hb_ok": 0, "hb_fail": 0, "get_ok": 0, "get_fail": 0, "ws_reconnects": 0}
stop = time.time() + MINUTES * 60


def ws_open():
    s = socket.create_connection(("127.0.0.1", lport), 30)
    s.settimeout(30)
    key = base64.b64encode(os.urandom(16)).decode()
    s.sendall(("GET / HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (SNAPP, key)).encode())
    buf = b""
    while b"\r\n\r\n" not in buf:
        d = s.recv(4096)
        if not d:
            raise OSError("closed during handshake")
        buf += d
    if b" 101 " not in buf.split(b"\r\n")[0]:
        raise OSError("handshake: %r" % buf[:60])
    return s


def ws_send(s, text):
    p = text.encode(); mask = os.urandom(4)
    hdr = bytes([0x81, 0x80 | len(p)]) if len(p) < 126 else bytes([0x81, 0xFE]) + struct.pack(">H", len(p))
    s.sendall(hdr + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(p)))


def ws_recv(s):
    def exact(n):
        b = b""
        while len(b) < n:
            d = s.recv(n - len(b))
            if not d:
                raise OSError("closed")
            b += d
        return b
    a, b = exact(2)
    n = b & 0x7F
    if n == 126:
        n = struct.unpack(">H", exact(2))[0]
    elif n == 127:
        n = struct.unpack(">Q", exact(8))[0]
    return exact(n)


def ws_loop():
    s = None; n = 0
    while time.time() < stop:
        try:
            if s is None:
                t = time.time(); s = ws_open()
                log("ws open %.1f s" % (time.time() - t))
            n += 1; msg = "hb %d" % n
            t = time.time(); s.settimeout(15); ws_send(s, msg)
            got = ws_recv(s).decode(errors="replace")
            if got != msg:
                raise OSError("bad echo %r" % got)
            stats["hb_ok"] += 1
            if time.time() - t > 3:
                log("hb slow %.1f s" % (time.time() - t))
        except Exception as e:
            stats["hb_fail"] += 1; stats["ws_reconnects"] += 1
            log("FAIL hb after %.1f s: %s" % (time.time() - t, e))
            try:
                s.close()
            except Exception:
                pass
            s = None
            time.sleep(1); continue
        time.sleep(30)


def get_loop():
    while time.time() < stop:
        time.sleep(random.uniform(5, 60))
        t = time.time()
        try:
            c = socket.create_connection(("127.0.0.1", lport), 20); c.settimeout(20)
            c.sendall(("GET /x HTTP/1.1\r\nHost: %s\r\n\r\n" % SNAPP).encode())
            d = c.recv(200)
            c.close()
            if not d:
                raise OSError("closed with no reply")
            stats["get_ok"] += 1
            if time.time() - t > 3:
                log("get slow %.1f s" % (time.time() - t))
        except Exception as e:
            stats["get_fail"] += 1
            log("FAIL get after %.1f s: %s" % (time.time() - t, e))


ts = [threading.Thread(target=ws_loop), threading.Thread(target=get_loop)]
[t.start() for t in ts]; [t.join() for t in ts]
log("stats", json.dumps(stats))
try:
    h.stdin.close(); h.wait(15)
except Exception:
    h.kill()
if ADB:
    adb("forward", "--remove", "tcp:28090")
    adb("pull", f"{DEV}/helper.log", os.path.join(OUT, "helper.log"))
    adb("shell", f"pkill -f '{DEV}/[l]okinet-helper'")
keys = ("no reply from the remote", "lost; closed", "peer silent", "redial", "network_changed")
for line in open(os.path.join(OUT, "helper.log"), errors="replace"):
    if any(k in line for k in keys):
        print("helper:", line.rstrip()[:240])
print("RESULT", "PASS" if stats["hb_fail"] == 0 and stats["get_fail"] == 0 else "FAIL", json.dumps(stats))
