#!/usr/bin/env python3
"""Finding G52: a sustained UDP stream through the helper, loss reported every 30 s, helper log kept.

    python3 -I tools/udp-stream-trace.py HELPER SNAPP.loki DATADIR [MINUTES] [SIZE] [INTERVAL_MS]

Default 10 min of 160 B every 20 ms (call rate) through the helper's UDP relay to the SNApp's echo
(:7000).  Each 30 s prints sent/received for packets sent in that window, so loss can be lined up
with path and intro changes in DATADIR/helper.log and the SNApp's log.
"""
import json, os, socket, subprocess, sys, threading, time

helper, addr, dd = sys.argv[1:4]
minutes = float(sys.argv[4]) if len(sys.argv) > 4 else 10
size = int(sys.argv[5]) if len(sys.argv) > 5 else 160
ival = float(sys.argv[6]) / 1000 if len(sys.argv) > 6 else 0.02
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
if not ready.wait(300): sys.exit("helper never ready")
p.stdin.write(json.dumps({"id": 1, "op": "udp", "host": addr, "port": 7000}) + "\n"); p.stdin.flush()
while 1 not in rep: time.sleep(0.1)
up = rep[1]["local_port"]
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.connect(("127.0.0.1", up)); u.settimeout(0.2)
sent_at = {}; got = set(); lock = threading.Lock(); stop = threading.Event()
def rx():
    while not stop.is_set():
        try: d = u.recv(4096)
        except socket.timeout: continue
        except OSError: time.sleep(0.01); continue
        with lock: got.add(int.from_bytes(d[:8], "big"))
threading.Thread(target=rx, daemon=True).start()
t0 = time.time(); seq = 0; nxt = t0; win = 30; total_s = total_g = 0
pad = bytes(max(0, size - 8))
print("start %s, relay port %d" % (time.strftime("%H:%M:%S"), up), flush=True)
while time.time() - t0 < minutes * 60:
    sent_at[seq] = time.time()
    try: u.send(seq.to_bytes(8, "big") + pad)
    except OSError: pass
    seq += 1; nxt += ival
    d = nxt - time.time()
    if d > 0: time.sleep(d)
time.sleep(5); stop.set()
# per-window loss, by send time
nwin = int(minutes * 60 // win) + 1
for w in range(nwin):
    ws = [s for s, t in sent_at.items() if w * win <= t - t0 < (w + 1) * win]
    if not ws: continue
    g = sum(1 for s in ws if s in got)
    total_s += len(ws); total_g += g
    print("%s +%3ds  sent %4d  got %4d  loss %5.1f %%" % (time.strftime("%H:%M:%S", time.localtime(t0 + w * win)), w * win, len(ws), g, 100 * (1 - g / len(ws))), flush=True)
print("RESULT %d/%d (%.1f %% loss)" % (total_g, total_s, 100 * (1 - total_g / max(total_s, 1))), flush=True)
p.stdin.close()
try: p.wait(10)
except Exception: p.kill()
