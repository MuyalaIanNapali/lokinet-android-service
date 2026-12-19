#!/usr/bin/env python3
"""Phase 6.6 measurements (plan §6.9 R1): a client's idle traffic per hour, and its CPU at a
1 Mbit/s UDP stream, measured on the helper the way the app uses it.

    python3 -I tools/measure-idle-cpu.py HELPER SNAPP.loki DATADIR IFACE [IDLE_MIN] [STREAM_S]

Run it where IFACE carries only this helper's traffic (e.g. inside its own container, IFACE=eth0).
1. Starts the helper, waits for ready, opens a tcp tunnel to :18080 (one GET, then one connection
   left open and silent, like the app's WebSocket) and a udp relay to :7000 (unused while idle).
2. Idle phase: IDLE_MIN minutes (default 15); prints IFACE rx/tx per minute and the helper's CPU.
LOGLEVEL=debug in the environment passes --log-level to the helper (more CPU; traffic unchanged).
3. Stream phase: STREAM_S seconds (default 60) of 1200 B UDP datagrams every 10 ms (0.96 Mbit/s)
   through the relay to the SNApp's echo; prints echoes received, IFACE traffic and helper CPU.
"""
import json, os, socket, subprocess, sys, threading, time, urllib.request

helper, addr, dd, iface = sys.argv[1:5]
idle_min = float(sys.argv[5]) if len(sys.argv) > 5 else 15
stream_s = float(sys.argv[6]) if len(sys.argv) > 6 else 60
tick = os.sysconf("SC_CLK_TCK")
os.makedirs(dd, exist_ok=True)

def netdev():
    for l in open("/proc/net/dev"):
        if l.strip().startswith(iface + ":"):
            f = l.split(":", 1)[1].split()
            return int(f[0]), int(f[8])
    raise SystemExit("no interface " + iface)

extra = ["--log-level", os.environ["LOGLEVEL"]] if os.environ.get("LOGLEVEL") else []
p = subprocess.Popen([helper, "--data-dir", dd] + extra, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=open(os.path.join(dd, "helper.log"), "w"), text=True)
def cpu():
    f = open("/proc/%d/stat" % p.pid).read().rsplit(")", 1)[1].split()
    return (int(f[11]) + int(f[12])) / tick
ready = threading.Event(); rep = {}
def rd():
    for line in p.stdout:
        m = json.loads(line)
        if m.get("ev") == "state" and m.get("value") == "ready": ready.set()
        if m.get("id") is not None: rep[m["id"]] = m
threading.Thread(target=rd, daemon=True).start()
def req(i, op, port):
    p.stdin.write(json.dumps({"id": i, "op": op, "host": addr, "port": port}) + "\n"); p.stdin.flush()
    t = time.time()
    while i not in rep and time.time() - t < 120: time.sleep(0.1)
    if not rep.get(i, {}).get("ok"): raise SystemExit("%s :%d failed: %s" % (op, port, rep.get(i)))
    return rep[i]["local_port"]

t0 = time.time()
if not ready.wait(300): raise SystemExit("helper never ready")
print("ready after %.1f s" % (time.time() - t0), flush=True)
tp = req(1, "tcp", 18080); up = req(2, "udp", 7000)
for _ in range(3):
    try:
        urllib.request.urlopen("http://127.0.0.1:%d/index.html" % tp, timeout=60).read(); break
    except Exception as e:
        print("GET retry:", e, flush=True)
idle = socket.create_connection(("127.0.0.1", tp), 10)   # left open and silent

# --- idle phase
time.sleep(30)  # let start-up traffic settle
rx0, tx0 = netdev(); c0 = cpu(); ts = time.time(); per = []
while time.time() - ts < idle_min * 60:
    time.sleep(60)
    rx, tx = netdev(); per.append(((rx - rx0) / 1024, (tx - tx0) / 1024)); rx0, tx0 = rx, tx
el = time.time() - ts; cpu_idle = cpu() - c0
tot_rx = sum(a for a, b in per); tot_tx = sum(b for a, b in per)
print("idle %.0f min: per minute rx/tx kB: %s" % (el / 60, " ".join("%.0f/%.0f" % x for x in per)), flush=True)
print("idle: %.1f MB/h down, %.1f MB/h up; helper CPU %.1f s in %.0f s = %.2f %% of a core"
      % (tot_rx / 1024 * 3600 / el, tot_tx / 1024 * 3600 / el, cpu_idle, el, 100 * cpu_idle / el), flush=True)

# --- stream phase: 1200 B every 10 ms through the relay
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.settimeout(0.001)
u.connect(("127.0.0.1", up))
payload = os.urandom(1192)
got = [0]; stop = [False]
def recv():
    u2 = u
    while not stop[0]:
        try:
            u2.recv(2048); got[0] += 1
        except socket.timeout:
            pass
        except OSError:
            time.sleep(0.01)
threading.Thread(target=recv, daemon=True).start()
rx0, tx0 = netdev(); c0 = cpu(); ts = time.time(); sent = 0; nxt = ts
while time.time() - ts < stream_s:
    u.send(sent.to_bytes(8, "big") + payload); sent += 1
    nxt += 0.01
    d = nxt - time.time()
    if d > 0: time.sleep(d)
time.sleep(3); stop[0] = True
el = time.time() - ts; c = cpu() - c0; rx, tx = netdev()
print("stream %.0f s: sent %d x 1200 B (%.2f Mbit/s offered), echoes %d (%.1f %%); iface rx %.2f / tx %.2f Mbit/s;"
      " helper CPU %.1f s = %.0f %% of a core"
      % (el, sent, sent * 1200 * 8 / stream_s / 1e6, got[0], 100 * got[0] / max(sent, 1),
         (rx - rx0) * 8 / el / 1e6, (tx - tx0) * 8 / el / 1e6, c, 100 * c / el), flush=True)
idle.close(); p.stdin.close()
try: p.wait(10)
except Exception: p.kill()
