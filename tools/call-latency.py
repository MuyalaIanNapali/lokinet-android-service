#!/usr/bin/env python3
"""Call-rate UDP latency through the helper: via the SNApp (today's call route, one leg) or
directly between two clients (`udp_peer`).

    python3 -I tools/call-latency.py snapp  HELPER SNAPP.loki OUTDIR [SECONDS] [ECHO_PORT]
    python3 -I tools/call-latency.py direct HELPER OUTDIR [SECONDS] [PEER_PORT]
    python3 -I tools/call-latency.py hijack HELPER OUTDIR
    python3 -I tools/call-latency.py ports  HELPER OUTDIR

`hijack`: the `direct` set-up, 100 s.  From 30-40 s another local socket sends to A's relay port;
          at 60 s A's app moves to a new socket.  Passes if the other socket gets nothing and
          nothing of it reaches B, the call carries on, and the new socket takes over within 20 s
          (F43).
`ports`:  the `direct` set-up, 80 s, with `peer_ports`.  A's app lists its socket; an unlisted
          socket sends at 20-30 s and 60-65 s; at 40 s the app lists a second socket and moves
          to it while the old one still sends every 0.5 s.  Passes if the unlisted socket gets
          nothing and nothing of it reaches B, the new socket gets replies within 1 s, and the
          call carries on.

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


MARKER = b"INTRUDER"


def hijack(dest, outdir, total=100.0, intrude=(30.0, 40.0), move_at=60.0):
    """F43: the app's socket sends call-rate packets; from `intrude` a second local socket sends one
    marker packet a second to the same relay port; at `move_at` the app moves to a new socket.
    The intruder must get nothing, its markers must not reach the peer (B echoes everything, so a
    forwarded marker would come back), the call must carry on, and the new socket must take over
    within 20 s (the helper waits for 15 s of silence from the old one)."""
    sa = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sa.bind(("127.0.0.1", 0))
    sa2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sa2.bind(("127.0.0.1", 0))
    si = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); si.bind(("127.0.0.1", 0))
    start = time.time()
    sent = {}
    got = {}                       # seq -> (socket name, t_recv)
    counts = {"sa": 0, "sa2": 0, "si": 0, "markers": 0}
    first_sa2 = [None]
    stop = threading.Event()
    lock = threading.Lock()

    def rx(sock, name):
        sock.settimeout(0.5)
        while not stop.is_set():
            try:
                data = sock.recv(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            with lock:
                counts[name] += 1
                if data.startswith(MARKER):
                    counts["markers"] += 1
                    continue
                if len(data) >= 16:
                    seq, ts = struct.unpack("!Qd", data[:16])
                    got.setdefault(seq, (name, time.time() - start))
                    if name == "sa2" and first_sa2[0] is None:
                        first_sa2[0] = time.time() - start
    for sock, name in ((sa, "sa"), (sa2, "sa2"), (si, "si")):
        threading.Thread(target=rx, args=(sock, name), daemon=True).start()

    seq = 0
    next_t = time.time()
    next_intr = intrude[0]
    while time.time() - start < total:
        t = time.time() - start
        sock = sa if t < move_at else sa2
        sent[seq] = t
        try:
            sock.sendto(struct.pack("!Qd", seq, time.time()) + b"\0" * (PKT - 16), dest)
        except OSError:
            pass
        if intrude[0] <= t < intrude[1] and t >= next_intr:
            si.sendto(MARKER + b"\0" * (PKT - len(MARKER)), dest)
            next_intr += 1.0
        seq += 1
        next_t += INTERVAL
        time.sleep(max(0, next_t - time.time()))
    time.sleep(3)
    stop.set()

    def loss(a, b):
        n = [q for q, t in sent.items() if a <= t < b]
        r = [q for q in n if q in got]
        return 100.0 * (1 - len(r) / max(1, len(n)))
    base = loss(10, intrude[0])
    during = loss(intrude[0], intrude[1] + 5)
    took = None if first_sa2[0] is None else first_sa2[0] - move_at
    with open(os.path.join(outdir, "hijack.txt"), "w") as f:
        f.write("counts %s\nloss before %.1f during %.1f\ntakeover %s\n" % (counts, base, during, took))
    checks = {
        "intruder_got_nothing": counts["si"] == 0,
        "no_marker_echoed": counts["markers"] == 0,
        "call_carried_on": during < 10,
        "new_socket_within_20s": took is not None and took <= 20,
    }
    ok = all(checks.values())
    return "RESULT %s %s intruder_rx=%d markers_back=%d loss_before=%.1f%% loss_during=%.1f%% takeover=%s" % (
        "PASS" if ok else "FAIL", " ".join(k for k, v in checks.items() if not v) or "all checks ok",
        counts["si"], counts["markers"], base, during, "none" if took is None else "%.1fs" % took)


def ports_test(helper, local_port, dest, outdir, total=80.0, move_at=40.0,
               intrude=((20.0, 30.0), (60.0, 65.0))):
    """peer_ports: only listed app ports are accepted and the listed port that sent last gets the
    replies at once.  The old socket keeps sending (every 0.5 s) after the move."""
    sa = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sa.bind(("127.0.0.1", 0))
    sa2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sa2.bind(("127.0.0.1", 0))
    si = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); si.bind(("127.0.0.1", 0))
    port_of = lambda s_: s_.getsockname()[1]
    r = helper.call("peer_ports", local_port=local_port, ports=[port_of(sa)])
    if not (r and r.get("ok")):
        return "RESULT FAIL peer_ports: %s" % r
    bad = helper.call("peer_ports", local_port=local_port, ports=[])
    start = time.time()
    sent = {}                      # seq -> (t, socket name)
    got = {}                       # seq -> socket name it came back on
    counts = {"sa": 0, "sa2": 0, "si": 0, "markers": 0}
    first_sa2 = [None]
    stop = threading.Event()
    lock = threading.Lock()

    def rx(sock, name):
        sock.settimeout(0.5)
        while not stop.is_set():
            try:
                data = sock.recv(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            with lock:
                counts[name] += 1
                if data.startswith(MARKER):
                    counts["markers"] += 1
                    continue
                if len(data) >= 16:
                    seq, _ = struct.unpack("!Qd", data[:16])
                    got.setdefault(seq, name)
                    if name == "sa2" and first_sa2[0] is None:
                        first_sa2[0] = time.time() - start
    for sock, name in ((sa, "sa"), (sa2, "sa2"), (si, "si")):
        threading.Thread(target=rx, args=(sock, name), daemon=True).start()

    seq = 0
    next_t = time.time()
    next_intr = 0.0
    next_old = 0.0
    moved = False
    while time.time() - start < total:
        t = time.time() - start
        if not moved and t >= move_at:
            r = helper.call("peer_ports", local_port=local_port, ports=[port_of(sa), port_of(sa2)])
            if not (r and r.get("ok")):
                stop.set()
                return "RESULT FAIL peer_ports (move): %s" % r
            moved = True
            t = time.time() - start
        if not moved:
            sock, name = sa, "sa"
        else:
            sock, name = sa2, "sa2"
            if t >= next_old:      # the old socket still sends now and then
                next_old = t + 0.5
                sa.sendto(struct.pack("!Qd", 10**9 + seq, time.time()) + b"\0" * (PKT - 16), dest)
        sent[seq] = (t, name)
        try:
            sock.sendto(struct.pack("!Qd", seq, time.time()) + b"\0" * (PKT - 16), dest)
        except OSError:
            pass
        if any(a <= t < b for a, b in intrude) and t >= next_intr:
            si.sendto(MARKER + b"\0" * (PKT - len(MARKER)), dest)
            next_intr = t + 1.0
        seq += 1
        next_t += INTERVAL
        time.sleep(max(0, next_t - time.time()))
    time.sleep(3)
    stop.set()

    def loss(a, b):
        n = [q for q, (t, _) in sent.items() if a <= t < b]
        return 100.0 * (1 - sum(1 for q in n if q in got) / max(1, len(n)))
    new = [q for q, (t, nm) in sent.items() if nm == "sa2" and q in got]
    follow = 100.0 * sum(1 for q in new if got[q] == "sa2") / max(1, len(new))
    took = None if first_sa2[0] is None else first_sa2[0] - move_at
    before, after = loss(10, move_at), loss(move_at + 1, total)
    with open(os.path.join(outdir, "ports.txt"), "w") as f:
        f.write("counts %s\nloss before %.1f after %.1f\nfollow %.1f%%\nfirst reply on new %s\nempty list: %s\n"
                % (counts, before, after, follow, took, bad))
    checks = {
        "unlisted_got_nothing": counts["si"] == 0,
        "no_marker_echoed": counts["markers"] == 0,
        "new_socket_within_1s": took is not None and took <= 1.0,
        "replies_follow_new_socket": follow >= 90,
        "call_carried_on": before < 10 and after < 10,
        "empty_list_refused": bool(bad) and not bad.get("ok"),
    }
    ok = all(checks.values())
    return ("RESULT %s %s unlisted_rx=%d markers_back=%d first_reply_new=%s follow=%.1f%% "
            "loss_before=%.1f%% loss_after=%.1f%%") % (
        "PASS" if ok else "FAIL", " ".join(k for k, v in checks.items() if not v) or "all checks ok",
        counts["si"], counts["markers"], "none" if took is None else "%.2fs" % took, follow, before, after)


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

    if mode in ("direct", "hijack", "ports"):
        helper, outdir = sys.argv[2], sys.argv[3]
        seconds = float(sys.argv[4]) if len(sys.argv) > 4 else 300
        port = int(sys.argv[5]) if len(sys.argv) > 5 else 5000
        os.makedirs(outdir, exist_ok=True)
        a = Helper(helper, os.path.join(outdir, "data-a"), os.path.join(outdir, "helper-a.log"))
        b = Helper(helper, os.path.join(outdir, "data-b"), os.path.join(outdir, "helper-b.log"))
        try:
            if not (a.ready.wait(300) and b.ready.wait(300)):
                print("RESULT FAIL helpers never ready"); return 1
            need = "peer_ports" if mode == "ports" else "udp_peer"
            if need not in (a.hello or {}).get("features", []):
                print("RESULT FAIL helper has no", need); return 1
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
            dest = ("127.0.0.1", ra["local_port"])
            if mode == "direct":
                sa = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                sa.bind(("127.0.0.1", 0))
                print(measure(sa, dest, seconds, outdir), flush=True)
            elif mode == "hijack":
                print(hijack(dest, outdir), flush=True)
            else:
                print(ports_test(a, ra["local_port"], dest, outdir), flush=True)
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
