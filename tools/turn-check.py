#!/usr/bin/env python3
"""Phase 6 host check 10 (plan §6.9 R5): TURN allocation and relayed data through the helper's UDP relay.

    python3 -I tools/turn-check.py HELPER SNAPP.loki DATADIR

Run inside tools/client-image (it needs turnutils_uclient).  Opens a `udp` relay to the SNApp's
coturn (:3478, user test/test, realm lokinet.test), then runs turnutils_uclient against it: one
allocation, the peer is the SNApp's UDP echo (127.0.0.1:7000 on the SNApp, coturn relays to it),
20 messages of 160 B.  Pass: allocation succeeds and relayed messages come back.
"""
import json, os, re, subprocess, sys, threading, time

helper, addr, dd = sys.argv[1:4]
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
def finish(ok, msg):
    print(("RESULT PASS " if ok else "RESULT FAIL ") + msg, flush=True)
    try: p.stdin.close(); p.wait(10)
    except Exception: p.kill()
    sys.exit(0 if ok else 1)
if not ready.wait(300): finish(False, "helper never ready")
p.stdin.write(json.dumps({"id": 1, "op": "udp", "host": addr, "port": 3478}) + "\n"); p.stdin.flush()
t = time.time()
while 1 not in rep and time.time() - t < 120: time.sleep(0.1)
if not rep.get(1, {}).get("ok"): finish(False, "udp relay: %s" % rep.get(1))
lp = rep[1]["local_port"]
for attempt in range(3):
    # usage: turnutils_uclient [options] SERVER; -c: no RTCP second allocation, -X: IPv4 relay
    cmd = ["turnutils_uclient", "-p", str(lp), "-u", "test", "-w", "test", "-e", "127.0.0.1", "-r", "7000",
           "-m", "1", "-n", "20", "-l", "160", "-c", "-X", "127.0.0.1"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    out = r.stdout + r.stderr
    open(os.path.join(dd, "uclient-%d.txt" % attempt), "w").write(" ".join(cmd) + "\n" + out)
    alloc = re.search(r"allocate.*success|Total connect time", out, re.I)
    tots = re.findall(r"start_mclient: tot_send_msgs=(\d+), tot_recv_msgs=(\d+)", out)  # the final total
    sent, got = (int(tots[-1][0]), int(tots[-1][1])) if tots else (0, 0)
    loss = re.search(r"Total lost packets (\d+) \(([\d.]+)%\)", out)
    rtt = re.search(r"Average round trip delay ([\d.]+) ms", out)
    print("attempt %d: rc=%d allocation=%s sent=%d recv=%d %s %s" % (attempt + 1, r.returncode, bool(alloc), sent, got,
          loss.group(0) if loss else "", rtt.group(0) if rtt else ""), flush=True)
    if got > 0:
        finish(True, "allocation and relayed data through the helper (%d of %d back)" % (got, sent))
    time.sleep(10)
finish(False, "no relayed data (see %s/uclient-*.txt)" % dd)
