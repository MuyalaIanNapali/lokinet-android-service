#!/usr/bin/env python3
"""Phase 6.7 soak through the host helper against the Docker test SNApp.

    tools/soak.py HELPER SNAPP.loki OUTDIR [MINUTES]        (default 120)

Schedule (minutes from ready):
  every 60 s       GET /index.html on one TCP tunnel port
  every 25 s       WebSocket ping (a text frame, echo expected) on one connection kept open through
                   a tunnel to the SNApp's WebSocket echo (port 18082); reconnects after a failure
  10 -> 30         UDP stream through the helper's UDP relay: 160 B every 20 ms to the SNApp's
                   UDP echo (port 7000); loss and RTT recorded per minute
  60               `docker restart` of the SNApp (daemon restart)
  90               `network_changed` on the helper (network switch)
  every 60 s       helper RSS (kB) and open fd count

Writes OUTDIR/soak.csv (one row per minute) and OUTDIR/summary.txt.  Pass: helper alive at the
end, no RSS/fd growth trend (last-30-min median within 25 % / +5 fds of the 15-45 min median),
and GETs working again within 5 min after the restart and after network_changed.

ADB=1: run HELPER on the phone instead (pushed to /data/local/tmp).  TCP goes through `adb forward`;
UDP goes through tools/udp-bridge.c on the phone (UDP_BRIDGE=path of the arm64 binary), so it crosses
the helper's UDP relay, plus the bridge and USB.  RSS is then VmRSS + VmSwap (zram).  ADB=1 also
samples /proc/PID/stat for CPU seconds (last column; host runs leave it empty).
"""
import json
import os
import select
import socket
import statistics
import subprocess
import sys
import threading
import time

HELPER, SNAPP, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
MINUTES = int(sys.argv[4]) if len(sys.argv) > 4 else 120
os.makedirs(OUT, exist_ok=True)
DATA = os.path.expanduser("~/.cache/lokinet-e2e/soak")
os.makedirs(DATA, exist_ok=True)

ADB = os.environ.get("ADB") == "1"
DEV = "/data/local/tmp"
dev_pid = None
bridge = None
forwards = []          # remove only these at the end


def sh(c):
    return subprocess.run(["adb", "shell", c], capture_output=True, text=True, timeout=60).stdout.strip()


def forward(dev_port):
    p = int(subprocess.run(["adb", "forward", "tcp:0", f"tcp:{dev_port}"], capture_output=True,
                           text=True, check=True).stdout.strip())
    forwards.append(p)
    return p


log = open(os.path.join(OUT, "helper.log"), "w")
if ADB:
    BRIDGE = os.environ["UDP_BRIDGE"]
    sh("pkill -f lokinet-helper; pkill -f udp-bridge")
    for src, dst in ((HELPER, "lokinet-helper"), (BRIDGE, "udp-bridge")):
        subprocess.run(["adb", "push", src, f"{DEV}/{dst}"], check=True, capture_output=True)
        sh(f"chmod 755 {DEV}/{dst}")
    cmd = ["adb", "shell", "-T", f"cd {DEV} && exec ./lokinet-helper --data-dir {DEV}/lokinet-soak "
           f"2>{DEV}/lokinet-soak.log"]
else:
    cmd = [HELPER, "--data-dir", DATA]
h = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True,
                     bufsize=1)
lines, cv = [], threading.Condition()


def reader():
    for line in h.stdout:
        with cv:
            lines.append(json.loads(line))
            cv.notify_all()


threading.Thread(target=reader, daemon=True).start()


def wait_for(pred, timeout):
    end = time.time() + timeout
    with cv:
        while True:
            for m in lines:
                if pred(m):
                    return m
            left = end - time.time()
            if left <= 0:
                return None
            cv.wait(left)


next_id = [1]


def request(**kw):
    i = next_id[0]
    next_id[0] += 1
    h.stdin.write(json.dumps({"id": i, **kw}) + "\n")
    h.stdin.flush()
    return wait_for(lambda m: m.get("id") == i, 120)


def http_get(port, timeout=30):
    t = time.time()
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        s.settimeout(timeout)
        s.sendall(b"GET /index.html HTTP/1.0\r\nHost: x\r\n\r\n")
        buf = bytearray()
        while True:
            b = s.recv(65536)
            if not b:
                break
            buf.extend(b)
        s.close()
        return buf.startswith(b"HTTP/1.0 200"), time.time() - t
    except Exception:
        return False, time.time() - t


def proc_stats():
    if ADB:
        try:
            out = sh(f"grep -E '^Vm(RSS|Swap)' /proc/{dev_pid}/status; ls /proc/{dev_pid}/fd | wc -l; "
                     f"cat /proc/{dev_pid}/stat").splitlines()
            kb = sum(int(l.split()[1]) for l in out if l.startswith("Vm"))
            rest = [l for l in out if not l.startswith("Vm")]
            f = rest[1].rsplit(")", 1)[1].split()
            return kb, int(rest[0]), (int(f[11]) + int(f[12])) / 100
        except Exception:
            return None, None, None
    try:
        rss = next(int(l.split()[1]) for l in open(f"/proc/{h.pid}/status") if l.startswith("VmRSS"))
        fds = len(os.listdir(f"/proc/{h.pid}/fd"))
        return rss, fds, ""
    except Exception:
        return None, None, None


# UDP stream state (per-minute counters)
udp = {"sent": 0, "got": 0, "rtts": [], "lock": threading.Lock(), "stop": threading.Event()}


class Bridge:
    """The socket calls udp_stream uses, over tools/udp-bridge.c's framed TCP."""

    def __init__(self, port):
        self.s, self.buf = socket.create_connection(("127.0.0.1", port), timeout=10), b""
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def settimeout(self, t):
        # receive only: a timeout on a partial send would break the framing
        self.s.settimeout(None)
        self.t = t

    def recvfrom(self, _n):
        while len(self.buf) < 2 or len(self.buf) < 2 + int.from_bytes(self.buf[:2], "big"):
            if not select.select([self.s], [], [], self.t)[0]:
                raise socket.timeout
            b = self.s.recv(65536)
            if not b:
                raise OSError("bridge closed")
            self.buf += b
        n = int.from_bytes(self.buf[:2], "big")
        d, self.buf = self.buf[2:2 + n], self.buf[2 + n:]
        return d, None

    def sendto(self, data, _addr):
        self.s.sendall(len(data).to_bytes(2, "big") + data)

    def close(self):
        self.s.close()


def udp_stream(port, seconds):
    if ADB:
        s = Bridge(port)
    else:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.2)
    sent_at = {}

    def rx():
        while not udp["stop"].is_set():
            try:
                data, _ = s.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            seq = int.from_bytes(data[:8], "big")
            with udp["lock"]:
                if seq in sent_at:
                    udp["got"] += 1
                    udp["rtts"].append((time.time() - sent_at.pop(seq)) * 1000)

    th = threading.Thread(target=rx, daemon=True)
    th.start()
    end, seq = time.time() + seconds, 0
    while time.time() < end and not udp["stop"].is_set():
        with udp["lock"]:
            sent_at[seq] = time.time()
            udp["sent"] += 1
        try:
            s.sendto(seq.to_bytes(8, "big") + bytes(152), ("127.0.0.1", port))
        except OSError:
            pass
        seq += 1
        time.sleep(0.02)
    time.sleep(3)
    udp["stop"].set()
    th.join(2)
    s.close()


ws = {"ok": 0, "fail": 0, "lock": threading.Lock(), "stop": threading.Event()}


def ws_pinger(port):
    import base64
    def recv_exact(c, k):
        b = b""
        while len(b) < k:
            d = c.recv(k - len(b))
            if not d:
                raise OSError("closed")
            b += d
        return b
    def connect():
        c = socket.create_connection(("127.0.0.1", port), 30)
        c.settimeout(30)
        key = base64.b64encode(os.urandom(16))
        c.sendall(b"GET / HTTP/1.1\r\nHost: snapp\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  b"Sec-WebSocket-Key: " + key + b"\r\nSec-WebSocket-Version: 13\r\n\r\n")
        r = b""
        while b"\r\n\r\n" not in r:
            d = c.recv(4096)
            if not d:
                raise OSError("closed in handshake")
            r += d
        if not r.startswith(b"HTTP/1.1 101"):
            raise OSError("handshake refused")
        return c
    c, n = None, 0
    while not ws["stop"].is_set():
        try:
            if c is None:
                c = connect()
            msg = b"ping-%d" % n
            n += 1
            m = os.urandom(4)
            c.sendall(bytes([0x81, 0x80 | len(msg)]) + m + bytes(x ^ m[i % 4] for i, x in enumerate(msg)))
            b0, b1 = recv_exact(c, 2)
            data = recv_exact(c, b1 & 0x7F)
            ok = data == msg
        except (OSError, socket.timeout, ValueError):
            ok = False
        with ws["lock"]:
            ws["ok" if ok else "fail"] += 1
        if not ok and c is not None:
            try:
                c.close()
            except OSError:
                pass
            c = None
        ws["stop"].wait(25)


t0 = time.time()
if not wait_for(lambda m: m.get("ev") == "state" and m.get("value") == "ready", 600):
    print("not ready in 600 s")
    sys.exit(1)
start = time.time()
print(f"ready after {start - t0:.1f} s", flush=True)
tport = request(op="tcp", host=SNAPP, port=18080)["local_port"]
wsport = request(op="tcp", host=SNAPP, port=18082)["local_port"]
if ADB:
    dev_pid = sh("pidof lokinet-helper").split()[0]
    tport = forward(tport)
    wsport = forward(wsport)
threading.Thread(target=ws_pinger, args=(wsport,), daemon=True).start()

csv = open(os.path.join(OUT, "soak.csv"), "w")
csv.write("minute,get_ok,get_s,rss_kb,fds,udp_sent,udp_got,udp_median_ms,event,cpu_s,ws_ok,ws_fail\n")
rows, events = [], {}
udp_thread = None
for minute in range(MINUTES):
    target = start + 60 * minute
    time.sleep(max(0, target - time.time()))
    if h.poll() is not None:
        events[minute] = f"HELPER EXITED rc={h.returncode}"
        break
    event = ""
    if minute == 10:
        r = request(op="udp", host=SNAPP, port=7000)
        uport = r.get("local_port") if r else None
        if uport and ADB:
            bridge = subprocess.Popen(["adb", "shell", "-T", f"{DEV}/udp-bridge 7999 {uport}"],
                                      stdin=subprocess.DEVNULL, stdout=log, stderr=log)
            time.sleep(1)
            uport = forward(7999)
        if uport:
            udp_thread = threading.Thread(target=udp_stream, args=(uport, 20 * 60), daemon=True)
            udp_thread.start()
            event = f"udp stream start (relay {uport})"
        else:
            event = f"udp relay failed {r}"
    if minute == 60:
        subprocess.run(["docker", "restart", "lokinet-test-snapp"], capture_output=True)
        event = "SNApp restarted"
    if minute == 90:
        request(op="network_changed")
        event = "network_changed"
    ok, dt = http_get(tport)
    rss, fds, cpu = proc_stats()
    with udp["lock"]:
        us, ug, rt = udp["sent"], udp["got"], udp["rtts"]
        udp["sent"], udp["got"], udp["rtts"] = 0, 0, []
    med = f"{statistics.median(rt):.0f}" if rt else ""
    with ws["lock"]:
        wok, wfail = ws["ok"], ws["fail"]
        ws["ok"], ws["fail"] = 0, 0
    row = (minute, int(ok), f"{dt:.2f}", rss, fds, us, ug, med, event, cpu, wok, wfail)
    rows.append(row)
    if event:
        events[minute] = event
    csv.write(",".join(str(x) for x in row) + "\n")
    csv.flush()
    print(",".join(str(x) for x in row), flush=True)

ws["stop"].set()
alive = h.poll() is None and (not ADB or bool(sh("pidof lokinet-helper")))
h.stdin.close()
try:
    h.wait(15)
except subprocess.TimeoutExpired:
    h.kill()
if ADB:
    if bridge:
        sh("pkill -f udp-bridge")
        bridge.wait(10)
    for p in forwards:
        subprocess.run(["adb", "forward", "--remove", f"tcp:{p}"], capture_output=True)
    subprocess.run(["adb", "pull", f"{DEV}/lokinet-soak.log", os.path.join(OUT, "helper-device.log")],
                   capture_output=True)


def recovered_after(m0):
    """minutes until the first OK GET at or after minute m0 (None if never)"""
    for r in rows:
        if r[0] >= m0 and r[1]:
            return r[0] - m0
    return None


def med(sel):
    v = [x for x in sel if x is not None]
    return statistics.median(v) if v else None


rss_mid = med(r[3] for r in rows if 15 <= r[0] < 45)
rss_end = med(r[3] for r in rows if r[0] >= MINUTES - 30)
fd_mid = med(r[4] for r in rows if 15 <= r[0] < 45)
fd_end = med(r[4] for r in rows if r[0] >= MINUTES - 30)
gets_ok = sum(r[1] for r in rows)
udp_sent = sum(r[5] for r in rows)
udp_got = sum(r[6] for r in rows)
rec_restart = recovered_after(60) if MINUTES > 60 else 0
rec_net = recovered_after(90) if MINUTES > 90 else 0
growth_ok = (rss_mid and rss_end and rss_end <= rss_mid * 1.25) and (fd_end is not None and fd_mid is not None and fd_end <= fd_mid + 5)
passed = alive and growth_ok and rec_restart is not None and rec_restart <= 5 and rec_net is not None and rec_net <= 5
summary = [
    f"RESULT {'PASS' if passed else 'FAIL'}",
    f"minutes run: {len(rows)}/{MINUTES}; helper alive at end: {alive}",
    f"GETs ok: {gets_ok}/{len(rows)}",
    f"WebSocket pings ok: {sum(r[10] for r in rows)}, failed: {sum(r[11] for r in rows)}",
    f"UDP: {udp_got}/{udp_sent} echoed ({100 * (1 - udp_got / udp_sent):.1f} % loss)" if udp_sent else "UDP: none sent",
    f"RSS kB median 15-45 min {rss_mid}, last 30 min {rss_end}; fds {fd_mid} -> {fd_end}",
    f"first OK GET after SNApp restart: +{rec_restart} min; after network_changed: +{rec_net} min",
    "events: " + "; ".join(f"{m}: {e}" for m, e in sorted(events.items())),
]
open(os.path.join(OUT, "summary.txt"), "w").write("\n".join(summary) + "\n")
print("\n".join(summary))
sys.exit(0 if passed else 1)
