#!/usr/bin/env python3
"""G36 real-suspend test: watch the SNApp and two helpers across a system suspend.

    tools/suspend-test.py SNAPP.loki OUTDIR NEW_HELPER OLD_HELPER [MAX_WAIT_S]

Waits for both helpers to work, then for CLOCK_BOOTTIME - CLOCK_MONOTONIC to jump by > 60 s (a real
suspend).  After the wake it records, for 20 min: confirmed introset publishes by the SNApp
(docker logs) and by each helper, GETs through the existing tunnels, then a GET from a fresh
helper.  Introsets are valid 20 min (path::default_lifetime), so only a suspend well over 20 min
separates a fixed clock from a broken one; OLD_HELPER (pre-G36) is the control.
No network_changed is sent.
"""
import json, os, re, socket, subprocess, sys, threading, time

SNAPP, OUT, NEW, OLD = sys.argv[1:5]
MAX_WAIT = int(sys.argv[5]) if len(sys.argv) > 5 else 6 * 3600
C = "lokinet-test-snapp"
os.makedirs(OUT, exist_ok=True)


def gap():
    return time.clock_gettime(time.CLOCK_BOOTTIME) - time.clock_gettime(time.CLOCK_MONOTONIC)


def say(m):
    line = f"{time.strftime('%Y-%m-%d %H:%M:%S')} {m}"
    print(line, flush=True)
    with open(f"{OUT}/summary.txt", "a") as f:
        f.write(line + "\n")


class Helper:
    def __init__(self, name, path):
        self.name, self.port, self.lines = name, None, []
        d = os.path.expanduser(f"~/.cache/lokinet-e2e/suspend-{name}")
        os.makedirs(d, exist_ok=True)
        self.logpath = f"{OUT}/helper-{name}.log"
        self.p = subprocess.Popen([path, "--data-dir", d], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=open(self.logpath, "w"),
                                  text=True, bufsize=1)
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for l in self.p.stdout:
            try:
                self.lines.append(json.loads(l))
            except ValueError:
                pass

    def wait(self, pred, t):
        end = time.time() + t
        while time.time() < end:
            for m in list(self.lines):
                if pred(m):
                    return m
            time.sleep(0.2)

    def open(self):
        t = time.time()
        if not self.wait(lambda m: m.get("ev") == "state" and m.get("value") == "ready", 600):
            return False
        self.p.stdin.write(json.dumps({"id": 1, "op": "tcp", "host": SNAPP, "port": 18080}) + "\n")
        self.p.stdin.flush()
        m = self.wait(lambda m: m.get("id") == 1, 120)
        self.port = (m or {}).get("local_port")
        say(f"{self.name}: ready and tunnel open after {time.time() - t:.0f} s")
        return self.port is not None

    def get(self, timeout=15):
        try:
            s = socket.create_connection(("127.0.0.1", self.port), timeout=timeout)
            s.settimeout(timeout)
            s.sendall(b"GET /index.html HTTP/1.0\r\nHost: x\r\n\r\n")
            b = bytearray()
            while (x := s.recv(65536)):
                b.extend(x)
            s.close()
            return b.startswith(b"HTTP/1.0 200")
        except Exception:
            return False

    def confirmed(self):
        return len(re.findall(r"publish confirmed", open(self.logpath, errors="replace").read()))


def snapp_confirmed(since):
    o = subprocess.run(["docker", "logs", "-t", "--since", str(int(since)), C], capture_output=True,
                       text=True)
    return [l.split()[0] for l in (o.stdout + o.stderr).splitlines() if "publish confirmed" in l]


new = Helper("new", NEW)
if not new.open():
    say("ABORT: new helper never ready"); sys.exit(1)
old = Helper("old", OLD)
if not old.open():
    say("ABORT: old helper never ready"); sys.exit(1)
for h in (new, old):
    for _ in range(18):
        if h.get():
            break
        time.sleep(10)
    else:
        say(f"ABORT: {h.name} no GET before the suspend"); sys.exit(1)
g0, start = gap(), time.time()
say(f"READY TO SUSPEND. new/old GET ok; confirmed new={new.confirmed()} old={old.confirmed()}; "
    f"boottime-monotonic={g0:.0f} s")
last = 0
while gap() - g0 < 60:
    if time.time() - start > MAX_WAIT:
        say("ABORT: no suspend seen"); sys.exit(1)
    if time.time() - last > 120:          # keep both tunnels in use, as an app would
        new.get(); old.get()
        last = time.time()
    time.sleep(1)
wake = time.time()
slept = gap() - g0
base = {h.name: h.confirmed() for h in (new, old)}
say(f"WOKE after {slept / 60:.1f} min of suspend" + ("" if slept > 25 * 60 else
    "  ** under 25 min: too short to separate old from new **"))
say("route: " + subprocess.run(["ip", "route", "show", "default"], capture_output=True,
                               text=True).stdout.strip().replace("\n", " | "))


def try_fresh(h):
    ok = h.open()
    for _ in range(12):
        if ok and h.get():
            say(f"fresh helper: GET ok at +{time.time() - wake:.0f} s")
            return
        time.sleep(10)
    say("fresh helper: no OK GET")


first, snapp_first, online = {}, None, None
fresh = None
while time.time() - wake < 1200:
    el = time.time() - wake
    if online is None and subprocess.run(["ping", "-c1", "-W2", "1.1.1.1"],
                                         capture_output=True).returncode == 0:
        online = el
        say(f"network back {el:.0f} s after the wake")
    for h in (new, old):
        if h.name not in first and h.get():
            first[h.name] = time.time() - wake
            say(f"{h.name}: first OK GET {first[h.name]:.0f} s after the wake")
    sc = snapp_confirmed(wake)
    if sc and snapp_first is None:
        snapp_first = el
        say(f"SNApp: first confirmed publish at {sc[0]} (seen {el:.0f} s after the wake)")
    if snapp_first is not None and fresh is None:
        fresh = Helper("fresh", NEW)
        threading.Thread(target=try_fresh, args=(fresh,), daemon=True).start()
    time.sleep(10)
say(f"RESULT over 20 min: SNApp confirmed={len(snapp_confirmed(wake))}; "
    f"new confirmed={new.confirmed() - base['new']} first_get={first.get('new')}; "
    f"old confirmed={old.confirmed() - base['old']} first_get={first.get('old')}; "
    f"alive new={new.p.poll() is None} old={old.p.poll() is None}")
for h in (new, old, fresh):
    if h:
        h.p.stdin.close()
        try: h.p.wait(15)
        except Exception: h.p.kill()
o = subprocess.run(["docker", "logs", "-t", "--since", str(int(start)), C], stdout=subprocess.PIPE,
                   stderr=subprocess.STDOUT, text=True).stdout
open(f"{OUT}/snapp.log", "w").write(o)
