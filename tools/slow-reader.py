#!/usr/bin/env python3
"""android (G58): a local reader that pauses must not break a `tcp` tunnel.

Usage: slow-reader.py HELPER DEST OUTDIR [PAUSE_S] [SHA256]

Starts the helper, opens a `tcp` tunnel to DEST:18080, sends GET /32m.bin, reads 2 MiB, stops
reading for PAUSE_S seconds (default 300; it must outlast the loopback socket buffers, up to ~4 MiB), then reads to the end.  Logs the helper's RSS every
5 s.  PASS if the same connection delivers the whole body, its sha256 matches SHA256 (when
given), the helper log has no ErrorEvent, and RSS grew by less than 8 MiB during the pause
(the RSS check is meaningless under ASan, whose quarantine makes RSS climb throughout).
"""
import hashlib, json, os, socket, subprocess, sys, threading, time

PATH_ = "/32m.bin"
SIZE = 32 * 1024 * 1024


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
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            m = json.loads(line)
            if m.get("ev") == "state" and m.get("value") == "ready":
                self.ready.set()
            if m.get("id") is not None:
                with self.cv:
                    self.replies[m["id"]] = m
                    self.cv.notify_all()

    def call(self, op, timeout=180, **kw):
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

    def rss_kb(self):
        try:
            for l in open(f"/proc/{self.p.pid}/status"):
                if l.startswith("VmRSS:"):
                    return int(l.split()[1])
        except OSError:
            pass
        return -1

    def stop(self):
        try:
            self.p.stdin.close()
            self.p.wait(15)
        except Exception:
            self.p.kill()


def main():
    helper, dest, outdir = sys.argv[1:4]
    pause = float(sys.argv[4]) if len(sys.argv) > 4 else 300.0
    want_sha = sys.argv[5] if len(sys.argv) > 5 else None
    os.makedirs(outdir, exist_ok=True)
    log = os.path.join(outdir, "helper.log")
    h = Helper(helper, os.path.join(outdir, "data"), log)
    res = dict(pause_s=pause)
    rss = []
    stop_rss = threading.Event()

    def rss_loop():
        t0 = time.time()
        while not stop_rss.is_set():
            rss.append((round(time.time() - t0), h.rss_kb()))
            stop_rss.wait(5)
    try:
        if not h.ready.wait(300):
            print("RESULT FAIL helper not ready"); return 1
        r = h.call("tcp", host=dest, port=18080)
        if not r or not r.get("ok"):
            print("RESULT FAIL tcp:", r); return 1
        port = r["local_port"]
        threading.Thread(target=rss_loop, daemon=True).start()
        s = socket.socket()
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 128 * 1024)  # before connect: small window
        s.settimeout(120)
        s.connect(("127.0.0.1", port))
        s.sendall(f"GET {PATH_} HTTP/1.0\r\nHost: x\r\n\r\n".encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            c = s.recv(65536)
            if not c:
                break
            buf += c
        head, _, body = buf.partition(b"\r\n\r\n")
        sha = hashlib.sha256(body)
        got = len(body)
        t_start = time.time()
        err = None
        try:
            while got < 2 * 1024 * 1024:
                c = s.recv(65536)
                if not c:
                    break
                sha.update(c); got += len(c)
            res["paused_at"] = got
            rss_before = h.rss_kb()
            time.sleep(pause)
            res["rss_rise_kb"] = h.rss_kb() - rss_before
            t_resume = time.time()
            while True:
                c = s.recv(65536)
                if not c:
                    break
                sha.update(c); got += len(c)
            res["resume_s"] = round(time.time() - t_resume, 1)
        except OSError as e:
            err = repr(e)
        res.update(status=head.split(b"\r\n")[0].decode(errors="replace"), bytes=got,
                   total_s=round(time.time() - t_start, 1), error=err)
        digest = sha.hexdigest()
        res["sha_ok"] = (digest == want_sha) if want_sha else None
    finally:
        stop_rss.set()
        h.stop()
    logtxt = open(log, errors="replace").read()
    res["errorevents"] = logtxt.count("ErrorEvent")
    res["pauses"] = logtxt.count("local reader slow")
    checks = dict(full_body=res.get("bytes") == SIZE,
                  sha_ok=res.get("sha_ok") in (True, None),
                  no_errorevent=res["errorevents"] == 0,
                  rss_bounded=res.get("rss_rise_kb", 1 << 30) < 8 * 1024)
    res["checks"] = checks
    res["rss"] = rss
    with open(os.path.join(outdir, "slow-reader.txt"), "w") as f:
        json.dump(res, f, indent=1)
    print(json.dumps({k: v for k, v in res.items() if k != "rss"}))
    print("RESULT", "PASS" if all(checks.values()) else "FAIL",
          " ".join(f"{k}={v}" for k, v in checks.items()))
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
