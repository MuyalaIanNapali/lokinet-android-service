#!/usr/bin/env python3
"""Phase 6.4 checks that need a long-lived tunnel port, run through the host build of the helper
(HELPER_CONTRACT v1) against the Docker test SNApp (contrib/server/run-test-server.sh).

    tools/helper-e2e.py HELPER SNAPP.loki OUTDIR [--skip-idle] [--only 4,5,6,12,11]

Checks (in this order, the restart last because it disturbs everything):
  4  seq-100      100 sequential GETs, each on a fresh TCP connection to the same tunnel port
                  (the test backend is HTTP/1.0, so no keep-alive inside one TCP connection)
  5  parallel-16  16 parallel 1 MiB downloads through one tunnel port
  6  idle-5min    tunnel idle 5 min, then a GET on the same port (QUIC keep-alive, G29)
  12 netchange    network_changed during a 1 MiB download, then a GET on the same port <= 15 s
  11 restart      `docker restart` the SNApp, then GETs on the same port until one works (<= 60 s
                  after the SNApp is back; reports the time)
Prints PASS/FAIL per check; exit code = number of failures.  Standard library only.
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

HELPER, SNAPP, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
SKIP_IDLE = "--skip-idle" in sys.argv
ONLY = set(sys.argv[sys.argv.index("--only") + 1].split(",")) if "--only" in sys.argv else None


def want(num):
    return ONLY is None or str(num) in ONLY
os.makedirs(OUT, exist_ok=True)
DATA = os.path.expanduser("~/.cache/lokinet-e2e/helper-e2e")
os.makedirs(DATA, exist_ok=True)
fails = 0


def result(num, name, ok, detail):
    global fails
    fails += 0 if ok else 1
    line = f"{num:>2} {name:<12} {'PASS' if ok else 'FAIL'}  {detail}"
    print(line, flush=True)
    with open(os.path.join(OUT, "summary.txt"), "a") as f:
        f.write(line + "\n")


log = open(os.path.join(OUT, "helper.log"), "w")
h = subprocess.Popen([HELPER, "--data-dir", DATA], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=log, text=True, bufsize=1)
lines = []
cv = threading.Condition()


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


def http_get(port, path, timeout=60):
    """-> (status, bytes, seconds); status 0 on failure."""
    t = time.time()
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        s.settimeout(timeout)
        s.sendall(f"GET {path} HTTP/1.0\r\nHost: x\r\n\r\n".encode())
        buf = bytearray()
        while True:
            b = s.recv(65536)
            if not b:
                break
            buf.extend(b)
        s.close()
        head, _, body = bytes(buf).partition(b"\r\n\r\n")
        status = int(head.split()[1]) if head.startswith(b"HTTP/") else 0
        return status, len(body), time.time() - t
    except Exception:
        return 0, 0, time.time() - t


t0 = time.time()
if not wait_for(lambda m: m.get("ev") == "state" and m.get("value") == "ready", 480):
    result(1, "ready", False, "not ready in 480 s")
    sys.exit(1)
print(f"ready after {time.time() - t0:.1f} s", flush=True)
port = request(op="tcp", host=SNAPP, port=18080).get("local_port")

# 4: 100 sequential requests
times, ok = [], 0
for _ in range(100 if want(4) else 0):
    st, n, dt = http_get(port, "/index.html")
    ok += st == 200
    times.append(dt)
times.sort()
if want(4):
    result(4, "seq-100", ok == 100, f"{ok}/100 ok, median {times[50]:.2f} s, p95 {times[94]:.2f} s")

# 5: 16 parallel 1 MiB downloads
t = time.time()
if want(5):
  with ThreadPoolExecutor(16) as ex:
    res = list(ex.map(lambda _: http_get(port, "/1m.bin", timeout=480), range(16)))
  good = sum(1 for st, n, _ in res if st == 200 and n == 1 << 20)
  total = time.time() - t
  result(5, "parallel-16", good == 16,
         f"{good}/16 complete in {total:.0f} s ({16 * 8 / total:.2f} Mbit/s aggregate)")

# 6: idle tunnel, then reuse
if not SKIP_IDLE and want(6):
    time.sleep(300)
    st, n, dt = http_get(port, "/index.html")
    result(6, "idle-5min", st == 200, f"status {st} after 5 min idle, {dt:.1f} s")

# 12: network_changed during a download, then a GET on the same port within 15 s
if want(12):
  dl = {}
  th = threading.Thread(target=lambda: dl.update(r=http_get(port, "/1m.bin", timeout=120)))
  th.start()
  time.sleep(5)
  request(op="network_changed")
  t = time.time()
  got = None
  while time.time() - t < 60:
      st, n, dt = http_get(port, "/index.html", timeout=15)
      if st == 200:
          got = time.time() - t
          break
  th.join(130)
  dst = dl.get("r", (0, 0, 0))
  result(12, "netchange", got is not None and got <= 15,
         f"GET ok {got:.1f} s after network_changed; in-flight download: status {dst[0]}, "
         f"{dst[1]} B" if got is not None else "no successful GET within 60 s")

# 11: restart the SNApp, then GETs on the same port until one works
if not want(11):
    h.stdin.close()
    h.wait(10)
    sys.exit(fails)
warm = http_get(port, "/index.html")  # make sure the tunnel's quic connection is up
print(f"warm-up GET before restart: status {warm[0]}", flush=True)
t = time.time()
subprocess.run(["docker", "restart", "lokinet-test-snapp"], check=False, capture_output=True)
back = time.time()
got = None
while time.time() - back < 300:
    st, n, dt = http_get(port, "/index.html", timeout=30)
    if st == 200:
        got = time.time() - back
        break
    time.sleep(1)
result(11, "restart", got is not None and got <= 60,
       f"first OK GET {got:.0f} s after the SNApp restarted (restart took {back - t:.0f} s)"
       if got is not None else "no successful GET within 300 s")

h.stdin.close()
h.wait(10)
sys.exit(fails)
