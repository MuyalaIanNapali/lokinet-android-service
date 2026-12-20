#!/usr/bin/env python3
"""Call-rate UDP latency through the helper: via the SNApp (today's call route, one leg) or
directly between two clients (`udp_peer`).

    python3 -I tools/call-latency.py snapp  HELPER SNAPP.loki OUTDIR [SECONDS] [ECHO_PORT]
    python3 -I tools/call-latency.py direct HELPER OUTDIR [SECONDS] [PEER_PORT]

`snapp`:  one helper; 160-byte packets every 20 ms to the SNApp's UDP echo (default :7000).
`direct`: two helpers (A and B) on this machine.  Each opens `udp_peer` to the other; B's app echoes
          what it gets and A sends 160-byte packets every 20 ms.  The packets cross the network
          (A's path -> B's intro relay -> B's path), so it is a real client-to-client round trip.

Each packet carries a sequence number and a send time; the round trip is measured on return.
Writes OUTDIR/rtt.txt (one line per second: t, sent, received, median ms, p90 ms) and helper logs,
and prints a RESULT line: received/sent, loss, median/p90/p99 RTT after the first 10 s (set-up).
"""
import json, os, socket, statistics, struct, subprocess, sys, threading, time

PKT = 160
INTERVAL = 0.020
WARMUP = 10.0


class Helper:
    def __init__(self, path, datadir, log):
        os.makedirs(datadir, exist_ok=True)
        self.p = subprocess.Popen([path, "--data-dir", datadir, "--log-level", "info"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=open(log, "w"), text=True)
        self.ready = threading.Event()
        self.replies = {}
        self.cv = threading.Condition()
        self.next_id = 1
        self.hello = None
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            m = json.loads(line)
            if m.get("ev") == "hello":
                self.hello = m
            if m.get("ev") == "state" and m.get("value") == "ready":
                self.ready.set()
            if m.get("id") is not None:
                with self.cv:
                    self.replies[m["id"]] = m
                    self.cv.notify_all()

    def call(self, op, timeout=120, **kw):
        with self.cv:
            i = self.next_id
            self.next_id += 1
        self.p.stdin.write(json.dumps(dict(id=i, op=op, **kw)) + "\n")
        self.p.stdin.flush()
        end = time.time() + timeout
        with self.cv:
            while i not in self.replies and time.time() < end:
                self.cv.wait(1)
            return self.replies.get(i)

    def stop(self):
        try:
            self.p.stdin.close()
            self.p.wait(15)
        except Exception:
            self.p.kill()


def measure(sock, dest, seconds, outdir):
    sent = {}
    rtts = []          # (t_since_start, rtt_ms)
    start = time.time()
    stop = threading.Event()

    def rx():
        while not stop.is_set():
            try:
                data = sock.recv(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(data) < 16:
                continue
            seq, ts = struct.unpack("!Qd", data[:16])
            if seq in sent:
                now = time.time()
                rtts.append((ts - start, (now - ts) * 1000.0, seq))
                del sent[seq]
    sock.settimeout(0.5)
    t = threading.Thread(target=rx, daemon=True)
    t.start()
    seq = 0
    next_t = time.time()
    while time.time() - start < seconds:
        now = time.time()
        payload = struct.pack("!Qd", seq, now) + b"\0" * (PKT - 16)
        sent[seq] = now
        try:
            sock.sendto(payload, dest)
        except OSError:
            pass
        seq += 1
        next_t += INTERVAL
        time.sleep(max(0, next_t - time.time()))
    time.sleep(3)  # late replies
    stop.set()
    total = seq
    with open(os.path.join(outdir, "rtt.txt"), "w") as f:
        f.write("# second sent received median_ms p90_ms\n")
        for s in range(int(seconds)):
            got = sorted(r for (ts, r, q) in rtts if s <= ts < s + 1)
            n_sent = sum(1 for q in range(total) if s <= q * INTERVAL < s + 1)
            if got:
                f.write("%d %d %d %.0f %.0f\n" % (s, n_sent, len(got), statistics.median(got),
                                                   got[int(len(got) * 0.9)]))
            else:
                f.write("%d %d 0 - -\n" % (s, n_sent))
    steady = sorted(r for (ts, r, q) in rtts if ts >= WARMUP)
    steady_sent = sum(1 for q in range(total) if q * INTERVAL >= WARMUP)
    if not steady:
        return "RESULT FAIL nothing came back after the first %d s (sent %d)" % (WARMUP, total)
    loss = 100.0 * (1 - len(steady) / max(1, steady_sent))
    pct = lambda p: steady[min(len(steady) - 1, int(len(steady) * p))]
    ok = loss < 10
    return "RESULT %s received=%d/%d loss=%.1f%% rtt_ms median=%.0f p90=%.0f p99=%.0f min=%.0f" % (
        "PASS" if ok else "FAIL", len(steady), steady_sent, loss, statistics.median(steady), pct(0.9),
        pct(0.99), steady[0])


def main():
    mode = sys.argv[1]
    if mode == "snapp":
        helper, snapp, outdir = sys.argv[2], sys.argv[3], sys.argv[4]
        seconds = float(sys.argv[5]) if len(sys.argv) > 5 else 300
        port = int(sys.argv[6]) if len(sys.argv) > 6 else 7000
        os.makedirs(outdir, exist_ok=True)
        h = Helper(helper, os.path.join(outdir, "data"), os.path.join(outdir, "helper.log"))
        try:
            if not h.ready.wait(300):
                print("RESULT FAIL helper never ready"); return 1
            r = h.call("udp", host=snapp, port=port)
            if not r or not r.get("ok"):
                print("RESULT FAIL udp:", r); return 1
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(("127.0.0.1", 0))
            print(measure(s, ("127.0.0.1", r["local_port"]), seconds, outdir), flush=True)
        finally:
            h.stop()
        return 0

    if mode == "direct":
        helper, outdir = sys.argv[2], sys.argv[3]
        seconds = float(sys.argv[4]) if len(sys.argv) > 4 else 300
        port = int(sys.argv[5]) if len(sys.argv) > 5 else 5000
        os.makedirs(outdir, exist_ok=True)
        a = Helper(helper, os.path.join(outdir, "data-a"), os.path.join(outdir, "helper-a.log"))
        b = Helper(helper, os.path.join(outdir, "data-b"), os.path.join(outdir, "helper-b.log"))
        try:
            if not (a.ready.wait(300) and b.ready.wait(300)):
                print("RESULT FAIL helpers never ready"); return 1
            if "udp_peer" not in (a.hello or {}).get("features", []):
                print("RESULT FAIL helper has no udp_peer"); return 1
            addr_a = a.call("status")["address"]
            addr_b = b.call("status")["address"]
            print("A", addr_a, "B", addr_b, flush=True)
            rb = b.call("udp_peer", host=addr_a, port=port)
            ra = a.call("udp_peer", host=addr_b, port=port)
            if not (ra and ra.get("ok") and rb and rb.get("ok")):
                print("RESULT FAIL udp_peer:", ra, rb); return 1
            # B's app: echo everything back to where it came from (B's relay)
            sb = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            sb.bind(("127.0.0.1", 0))
            sb.sendto(b"hello", ("127.0.0.1", rb["local_port"]))  # register as B's app
            def echo():
                while True:
                    try:
                        d, src = sb.recvfrom(2048)
                        sb.sendto(d, src)
                    except OSError:
                        return
            threading.Thread(target=echo, daemon=True).start()
            t0 = time.time()
            sa = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            sa.bind(("127.0.0.1", 0))
            print(measure(sa, ("127.0.0.1", ra["local_port"]), seconds, outdir), flush=True)
            # closing the last peer relay stops publishing
            print("close A:", a.call("close", local_port=ra["local_port"]).get("ok"),
                  "close B:", b.call("close", local_port=rb["local_port"]).get("ok"), flush=True)
        finally:
            a.stop()
            b.stop()
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
