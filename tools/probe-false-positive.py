#!/usr/bin/env python3
"""The liveness probe (quic/tunnel.cpp probe_if_quiet) must not kill a healthy connection.

    tools/probe-false-positive.py HELPER SNAPP.loki OUTDIR

Each case leaves the tunnel quiet, then opens a local connection, which starts a 6 s probe:
  silent   echo port (18081): connect and send nothing; after 15 s the socket still echoes
  refused  port not in quic-listen (18099), four attempts, on its own tunnel
  idle     HTTP port: 20 s quiet, then GET, three times
PASS if every case works and the helper log has no "no reply from the remote".
A connection that really died during the run also shows up here; check the log before blaming
the probe.
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time

HELPER, SNAPP, OUT = sys.argv[1:4]
os.makedirs(OUT, exist_ok=True)
DATA = os.path.expanduser("~/.cache/lokinet-e2e/g32")
os.makedirs(DATA, exist_ok=True)
logpath = os.path.join(OUT, "helper.log")
h = subprocess.Popen([HELPER, "--data-dir", DATA], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=open(logpath, "w"), text=True, bufsize=1)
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
            if end - time.time() <= 0:
                return None
            cv.wait(end - time.time())


def tunnel(i, port):
    h.stdin.write(json.dumps({"id": i, "op": "tcp", "host": SNAPP, "port": port}) + "\n")
    h.stdin.flush()
    return wait_for(lambda m: m.get("id") == i, 120)["local_port"]


def conn(port):
    s = socket.create_connection(("127.0.0.1", port), timeout=30)
    s.settimeout(30)
    return s


def get(port):
    try:
        s = conn(port)
        s.sendall(b"GET /index.html HTTP/1.0\r\nHost: x\r\n\r\n")
        return s.recv(64).startswith(b"HTTP/1.0 200")
    except OSError:
        return False


def echo(s, data):
    try:
        s.sendall(data)
        got = b""
        while len(got) < len(data):
            b = s.recv(len(data) - len(got))
            if not b:
                return False
            got += b
        return got == data
    except OSError:
        return False


fails = 0


def result(name, ok):
    global fails
    n = open(logpath).read().count("no reply from the remote")
    good = ok and n == 0
    fails += not good
    print(f"{time.strftime('%H:%M:%S')} {name:8} {'PASS' if good else 'FAIL'} works={ok} "
          f"probe kills so far={n}", flush=True)


if not wait_for(lambda m: m.get("ev") == "state" and m.get("value") == "ready", 600):
    print("FAIL not ready")
    sys.exit(1)
http, ec, ref = tunnel(1, 18080), tunnel(2, 18081), tunnel(3, 18099)

s = conn(ec)
ok = echo(s, b"warm")
time.sleep(8)               # quiet, then a second connection that sends nothing for 15 s
quiet = conn(ec)
time.sleep(15)
result("silent", ok and echo(quiet, b"late") and echo(s, b"still here"))

refused = True
for _ in range(4):
    try:
        c = conn(ref)
        refused = refused and c.recv(16) == b""
    except socket.timeout:
        refused = False
    except OSError:
        pass                # reset: refused as well
    time.sleep(8)
result("refused", refused)

ok = get(http)
for _ in range(3):
    time.sleep(20)
    ok = get(http) and ok
result("idle", ok)

h.stdin.close()
h.wait(20)
print("RESULT", "PASS" if fails == 0 else "FAIL")
sys.exit(fails)
