#!/usr/bin/env python3
"""G32 regression: the client drops its session while the SNApp stays up, then redials.

    tools/g32-retag.py HELPER SNAPP.loki OUTDIR [ROUNDS] [CUT_SECONDS] [MODE]   (3, 45, stop)

Each round: GET OK on the tunnel port, then for CUT_SECONDS (longer than the client's 30 s QUIC
idle timeout, so the helper forgets the convo tag and redials with a new one):
  MODE stop  SIGSTOP the helper (the SNApp stays fully up: isolates the stale-tag problem)
  MODE net   `docker network disconnect` the SNApp (also measures the SNApp's own outage recovery)
then resume / reconnect and GET every 5 s until one works.
ADB=1: run HELPER on the phone instead (pushed to /data/local/tmp, port reached via `adb forward`,
signals and RSS via `adb shell`).  Before the G32 fix the SNApp kept replying on the old tag and
never recovered without a restart.  PASS if every round recovers within 180 s of reconnecting.
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time

HELPER, SNAPP, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
ROUNDS = int(sys.argv[4]) if len(sys.argv) > 4 else 3
CUT = int(sys.argv[5]) if len(sys.argv) > 5 else 45
MODE = sys.argv[6] if len(sys.argv) > 6 else "stop"
C, NET = "lokinet-test-snapp", "bridge"
os.makedirs(OUT, exist_ok=True)
DATA = os.path.expanduser("~/.cache/lokinet-e2e/g32")
os.makedirs(DATA, exist_ok=True)
log = open(os.path.join(OUT, "helper.log"), "w")
ADB = os.environ.get("ADB") == "1"
DEV = "/data/local/tmp"
if ADB:
    subprocess.run(["adb", "shell", "pkill -f lokinet-helper"], capture_output=True)
    subprocess.run(["adb", "push", HELPER, f"{DEV}/lokinet-helper"], check=True, capture_output=True)
    subprocess.run(["adb", "shell", f"chmod 755 {DEV}/lokinet-helper"], check=True)
    cmd = ["adb", "shell", "-T", f"cd {DEV} && exec ./lokinet-helper --data-dir {DEV}/lokinet-g32 "
           f"2>{DEV}/lokinet-g32.log"]
else:
    cmd = [HELPER, "--data-dir", DATA]
h = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True,
                     bufsize=1)
dev_pid = None


def sh(c):
    return subprocess.run(["adb", "shell", c], capture_output=True, text=True).stdout.strip()


def signal(sig):
    if ADB:
        sh(f"kill -{sig} {dev_pid}")
    else:
        os.kill(h.pid, {"STOP": 19, "CONT": 18}[sig])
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


def get(port, timeout=20):
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        s.settimeout(timeout)
        s.sendall(b"GET /index.html HTTP/1.0\r\nHost: x\r\n\r\n")
        buf = bytearray()
        while (b := s.recv(65536)):
            buf.extend(b)
        s.close()
        return buf.startswith(b"HTTP/1.0 200")
    except Exception:
        return False


def rss_kb():
    try:
        if ADB:
            return int(sh(f"grep VmRSS /proc/{dev_pid}/status").split()[1])
        return next(int(l.split()[1]) for l in open(f"/proc/{h.pid}/status") if l.startswith("VmRSS"))
    except Exception:
        return -1


def say(msg):
    line = f"{time.strftime('%H:%M:%S')} rss={rss_kb()}kB {msg}"
    print(line, flush=True)
    with open(os.path.join(OUT, "summary.txt"), "a") as f:
        f.write(line + "\n")


if not wait_for(lambda m: m.get("ev") == "state" and m.get("value") == "ready", 600):
    say("FAIL not ready")
    sys.exit(1)
h.stdin.write(json.dumps({"id": 1, "op": "tcp", "host": SNAPP, "port": 18080}) + "\n")
h.stdin.flush()
port = wait_for(lambda m: m.get("id") == 1, 120)["local_port"]
if ADB:
    dev_pid = sh("pidof lokinet-helper").split()[0]
    dev_port = port
    port = int(subprocess.run(["adb", "forward", "tcp:0", f"tcp:{dev_port}"], capture_output=True,
                              text=True).stdout.strip())
fails = 0
for r in range(1, ROUNDS + 1):
    t = time.time()
    warm = get(port)
    while not warm and time.time() - t < 180:
        time.sleep(5)
        warm = get(port)
    if not warm:            # never worked: not a reconnect result, and 180 s more won't tell us more
        say("ABORT: no OK warm GET within 180 s (SNApp or network down?)")
        fails = ROUNDS - r + 1 + fails
        break
    say(f"round {r}: warm GET ok after {time.time() - t:.0f} s; {MODE} for {CUT} s")
    if MODE == "net":
        subprocess.run(["docker", "network", "disconnect", NET, C], check=True)
        time.sleep(CUT)
        subprocess.run(["docker", "network", "connect", NET, C], check=True)
    else:
        signal("STOP")
        time.sleep(CUT)
        signal("CONT")
    back, got = time.time(), None
    while time.time() - back < 180:
        if get(port):
            got = time.time() - back
            break
        time.sleep(5)
    ok = got is not None
    fails += not ok
    say(f"round {r}: {'PASS' if ok else 'FAIL'} " +
        (f"first OK GET {got:.0f} s after resume" if ok else "no OK GET within 180 s"))
final_rss = rss_kb()
h.stdin.close()
h.wait(15)
if ADB:
    subprocess.run(["adb", "forward", "--remove", f"tcp:{port}"], capture_output=True)
    subprocess.run(["adb", "pull", f"{DEV}/lokinet-g32.log", os.path.join(OUT, "helper-device.log")],
                   capture_output=True)
say(f"final rss {final_rss} kB; RESULT {'PASS' if fails == 0 else 'FAIL'} ({ROUNDS - fails}/{ROUNDS})")
sys.exit(fails)
