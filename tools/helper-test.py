#!/usr/bin/env python3
"""End-to-end test of liblokinet_helper.so against HELPER_CONTRACT v1, over the live mainnet.

    tools/helper-test.py HELPER PROBE

Starts: an HTTP backend + a UDP echo backend, two serving lokinet-probe instances (TCP and UDP),
and the helper.  Then exercises the control pipe (hello, state, tcp, udp, status, close,
network_changed, errors, idempotency) and the loopback tunnels (HTTP GETs, UDP from 3 source
ports), and finally checks that closing stdin stops the helper within 5 s.
Prints PASS/FAIL per check; exit code = number of failures.  Standard library only.
"""
import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time

HELPER, PROBE = sys.argv[1], sys.argv[2]
work = tempfile.mkdtemp(prefix="helper-test-")
procs = []
results = []


def check(name, ok, detail=""):
    results.append((name, ok))
    print(f"{'PASS' if ok else 'FAIL'} {name}" + (f"  ({detail})" if detail else ""), flush=True)


def start(args, name, **kw):
    out = open(os.path.join(work, name + ".out"), "w")
    err = open(os.path.join(work, name + ".log"), "w")
    p = subprocess.Popen(args, stdout=out, stderr=err, **kw)
    procs.append(p)
    return p


def wait_line(path, prefix, timeout):
    end = time.time() + timeout
    while time.time() < end:
        try:
            for line in open(path):
                if line.startswith(prefix):
                    return line.strip()
        except FileNotFoundError:
            pass
        time.sleep(1)
    return None


# --- backends ---------------------------------------------------------------------------------
www = os.path.join(work, "www")
os.makedirs(www)
open(os.path.join(www, "index.html"), "w").write("hello helper\n")
here = os.path.dirname(os.path.abspath(__file__))
start([sys.executable, "-m", "http.server", "18180", "--bind", "127.0.0.1"], "http", cwd=www)

# --- serving lokinet instances ----------------------------------------------------------------
start([PROBE, "--ready-timeout", "600", "serve", "18180", "1800"], "srv-tcp")
start([PROBE, "--ready-timeout", "600", "udp-serve", "18182", "1800"], "srv-udp")

# --- the helper -------------------------------------------------------------------------------
helper = subprocess.Popen(
    [HELPER, "--data-dir", os.path.join(work, "helper-data"), "--log-level", "info"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(os.path.join(work, "helper.log"), "w"),
    text=True, bufsize=1)
procs.append(helper)
events = queue.Queue()
replies = {}
replies_cv = threading.Condition()
stdout_garbage = []


def reader():
    for line in helper.stdout:
        try:
            msg = json.loads(line)
        except ValueError:
            stdout_garbage.append(line)  # anything non-JSON on stdout is a contract violation
            continue
        if "ev" in msg:
            events.put(msg)
        else:
            with replies_cv:
                replies[msg.get("id")] = msg
                replies_cv.notify_all()


threading.Thread(target=reader, daemon=True).start()
next_id = [0]


def request(op, timeout=60, **kw):
    next_id[0] += 1
    rid = next_id[0]
    helper.stdin.write(json.dumps({"id": rid, "op": op, **kw}) + "\n")
    helper.stdin.flush()
    with replies_cv:
        replies_cv.wait_for(lambda: rid in replies, timeout)
        return replies.pop(rid, None)


def wait_event(pred, timeout):
    end = time.time() + timeout
    while time.time() < end:
        try:
            ev = events.get(timeout=max(0.1, end - time.time()))
        except queue.Empty:
            break
        if pred(ev):
            return ev
    return None


try:
    hello = wait_event(lambda e: e.get("ev") == "hello", 10)
    check("hello protocol 1", bool(hello) and hello.get("protocol") == 1, json.dumps(hello))
    check("hello version 0.9.16-android.*", bool(hello) and str(hello.get("version", "")).startswith("0.9.16-android"))

    r = request("tcp", host="x" * 52 + ".loki", port=443)
    check("tcp before ready -> not_ready", bool(r) and r.get("error") == "not_ready", json.dumps(r))

    t0 = time.time()
    ready = wait_event(lambda e: e.get("ev") == "state" and e.get("value") == "ready", 600)
    check("state ready", bool(ready), f"{time.time() - t0:.0f} s")

    r = request("status")
    check("status ready + address", bool(r) and r.get("state") == "ready" and str(r.get("address", "")).endswith(".loki"), json.dumps(r))

    r = request("tcp", host="example.com", port=443)
    check("bad_host for non-.loki", bool(r) and r.get("error") == "bad_host")
    helper.stdin.write("this is not json\n")
    helper.stdin.flush()
    time.sleep(0.5)
    r = request("frobnicate")
    check("unknown op -> bad_request", bool(r) and r.get("error") == "bad_request")

    srv_tcp = wait_line(os.path.join(work, "srv-tcp.out"), "READY", 600)
    srv_udp = wait_line(os.path.join(work, "srv-udp.out"), "READY", 600)
    if not srv_tcp or not srv_udp:
        check("serving instances ready", False)
        raise SystemExit
    tcp_addr, udp_addr = srv_tcp.split()[3], srv_udp.split()[3]
    wait_line(os.path.join(work, "srv-tcp.out"), "SERVING", 60)

    r = request("tcp", host=tcp_addr, port=18180)
    ok = bool(r) and r.get("ok")
    check("tcp tunnel", ok, json.dumps(r))
    if ok:
        lp = r["local_port"]
        r2 = request("tcp", host=tcp_addr, port=18180)
        check("tcp idempotent", bool(r2) and r2.get("local_port") == lp)
        good = 0
        for i in range(5):
            try:
                s = socket.create_connection(("127.0.0.1", lp), timeout=60)
                s.sendall(b"GET /index.html HTTP/1.0\r\nHost: x\r\n\r\n")
                data = b""
                while chunk := s.recv(65536):
                    data += chunk
                s.close()
                good += data.startswith(b"HTTP/1.0 200") and b"hello helper" in data
            except OSError:
                pass
        check("5 HTTP GETs through one tunnel port (EOF each)", good == 5, f"{good}/5")

    r = request("udp", host=udp_addr, port=18182)
    ok = bool(r) and r.get("ok")
    check("udp relay", ok, json.dumps(r))
    if ok:
        up = r["local_port"]
        socks = []
        for i in range(3):
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(("127.0.0.1", 0))
            s.settimeout(2)
            socks.append(s)
        got = [0, 0, 0]
        end = time.time() + 90
        while time.time() < end and min(got) == 0:
            for i, s in enumerate(socks):
                s.sendto(f"ping {i}".encode().ljust(1200, b"."), ("127.0.0.1", up))
            for i, s in enumerate(socks):
                try:
                    d, _ = s.recvfrom(65536)
                    if d.startswith(f"ping {i}".encode()) and len(d) == 1200:
                        got[i] += 1
                except socket.timeout:
                    pass
        check("udp echo from 3 source ports, 1200-byte payloads, replies to the right socket", min(got) > 0, f"{got}")
        flows = sum(1 for line in open(os.path.join(work, "srv-udp.out")) if line.startswith("UDP flow from"))
        # NB: the embedded UDP server keys flows by remote address only (finding G22), so this
        # only reaches 3 against the TUN daemon (Phase 6); against udp-serve expect 1.
        check("3 distinct flows at the remote (distinct 5-tuples)", flows >= 3, f"{flows} flows; embedded udp-serve collapses ports, see G22")

    r = request("network_changed")
    check("network_changed ok", bool(r) and r.get("ok"))

    r = request("tcp", host=tcp_addr, port=18180)
    if r and r.get("ok"):
        rc = request("close", local_port=r["local_port"])
        check("close tcp", bool(rc) and rc.get("ok"))
        rc = request("close", local_port=r["local_port"])
        check("close unknown port -> bad_request", bool(rc) and rc.get("error") == "bad_request")

    check("nothing but JSON on stdout", not stdout_garbage, f"{len(stdout_garbage)} stray lines")
    check("no key file in data dir", not any("key" in f for f in os.listdir(os.path.join(work, "helper-data"))),
          ",".join(os.listdir(os.path.join(work, "helper-data"))))

    t0 = time.time()
    helper.stdin.close()
    try:
        rc = helper.wait(timeout=10)
        check("stdin EOF -> exit 0 within 5 s", rc == 0 and time.time() - t0 <= 5.5, f"rc={rc} {time.time() - t0:.1f} s")
    except subprocess.TimeoutExpired:
        check("stdin EOF -> exit 0 within 5 s", False, "did not exit")
finally:
    for p in procs:
        if p.poll() is None:
            p.terminate()
    for p in procs:
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
    print(f"logs: {work}")
    fails = sum(1 for _, ok in results if not ok)
    print(f"{len(results) - fails}/{len(results)} checks passed")
    sys.exit(fails)
