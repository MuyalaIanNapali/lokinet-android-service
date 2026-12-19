#!/usr/bin/env python3
"""Regression test for issue B: `tcp` and `udp` must be idempotent per (op, host, port) also when
the requests arrive together (the helper handles each request line on its own thread).

    python3 -I tools/helper-concurrent.py HELPER SNAPP.loki [DATADIR]

Sends, in ONE write: 3 x tcp to :18080, 2 x tcp to :18081, 3 x udp to :7000, then checks that each
destination got exactly one local_port, that the tcp and udp ports differ, and that a GET through
the 18080 tunnel works.  Prints RESULT PASS/FAIL.
"""
import json, os, subprocess, sys, threading, time, urllib.request

helper, addr = sys.argv[1], sys.argv[2]
dd = sys.argv[3] if len(sys.argv) > 3 else os.path.expanduser("~/.cache/lokinet-e2e/concurrent")
os.makedirs(dd, exist_ok=True)
p = subprocess.Popen([helper, "--data-dir", dd], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=open(dd + ".log", "w"), text=True)
ready = threading.Event()
replies = {}
def reader():
    for line in p.stdout:
        m = json.loads(line)
        if m.get("ev") == "state" and m.get("value") == "ready":
            ready.set()
        if "id" in m and m["id"] is not None:
            replies[m["id"]] = m
threading.Thread(target=reader, daemon=True).start()

def finish(ok, msg):
    print(("RESULT PASS " if ok else "RESULT FAIL ") + msg, flush=True)
    try:
        p.stdin.close(); p.wait(10)
    except Exception:
        p.kill()
    sys.exit(0 if ok else 1)

if not ready.wait(300):
    finish(False, "helper never ready")

reqs = [(1, "tcp", 18080), (2, "tcp", 18080), (3, "tcp", 18080), (4, "tcp", 18081), (5, "tcp", 18081),
        (6, "udp", 7000), (7, "udp", 7000), (8, "udp", 7000)]
batch = "".join(json.dumps({"id": i, "op": op, "host": addr, "port": port}) + "\n" for i, op, port in reqs)
t0 = time.time()
p.stdin.write(batch); p.stdin.flush()   # one write: all eight requests land together
while len(replies) < len(reqs) and time.time() - t0 < 120:
    time.sleep(0.1)
if len(replies) < len(reqs):
    finish(False, "only %d of %d replies in 120 s" % (len(replies), len(reqs)))

ports = {}
for i, op, port in reqs:
    r = replies[i]
    if not r.get("ok"):
        finish(False, "request %d (%s :%d) failed: %s" % (i, op, port, r))
    ports.setdefault((op, port), set()).add(r["local_port"])
print("local ports per destination:", {"%s:%d" % k: sorted(v) for k, v in ports.items()},
      "replies in %.1f s" % (time.time() - t0), flush=True)
bad = {k: v for k, v in ports.items() if len(v) != 1}
if bad:
    finish(False, "not idempotent: " + str(bad))
if len({next(iter(v)) for v in ports.values()}) != len(ports):
    finish(False, "two destinations share a local port")

hp = next(iter(ports[("tcp", 18080)]))
for attempt in range(3):
    try:
        body = urllib.request.urlopen("http://127.0.0.1:%d/index.html" % hp, timeout=60).read()
        finish(True, "one port per destination; GET through it OK (%d bytes)" % len(body))
    except Exception as e:
        err = e
finish(False, "GET through the tunnel failed: %s" % err)
