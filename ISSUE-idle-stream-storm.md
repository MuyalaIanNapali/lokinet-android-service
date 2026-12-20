# Issue from the app's session: idle streams flood the network

Found 2026-11-25 with helper 14:56 and daemon 14:54, while testing the app on a Galaxy A35 and then without
The app on the laptop. Nothing in this tree was changed; this file is the only thing added.
Status: **A fixed 2026-11-26 (finding G46); B fixed 2026-11-26 (per-destination lock in the helper, test `tools/helper-concurrent.py`); C not investigated (see `progress.md`: G44/G45 and the Wi-Fi throttling cover similar symptoms).** **D (2026-12-19) open: tunnel drops with the peer silent, on phones, with no network change.**

## A. An idle open stream floods the network (blocker)

One tunnel, one connection that stays open with nothing sent on it: helper and daemon exchange
100-650 kB/s each way without end (about 1000 packets/s of ~420 B at the daemon), and the helper
uses 30-110 % of a core. Requests whose connection closes at once leave it quiet, and it stopped when
The app was stopped; closing a stream in mid-storm was not tried. Loopback at both ends carries ~0.

| Run | Daemon rx, 5 s samples |
|---|---|
| GET, connection closed after it | 14 0 0 25 1 1 0 2 0 1 0 1 0 1 0 |
| 3 tunnels, a GET on each, closed | 10 2 1 0 1 2 2 0 1 2 0 1 0 2 1 |
| Connection opened, nothing sent | 2 15 399 389 512 646 637 604 608 423 |
| HTTP keep-alive left open after a 401 | 163 322 258 242 268 286 263 381 345 331 |
| WebSocket with only a heartbeat every 30 s, 150 s | 101-601 throughout, 45 s of helper CPU |
| The app on a Galaxy A35 (one helper, one tunnel) | 80-430 for most of 200 s; once quiet for 24 s, then back |

Measured with it running: the phone's ping to 1.1.1.1 had 30 % loss and 2.9 s RTT; 0 % and 0.24 s once the
app was stopped. Paths died on both sides and connections were reset in that time; that the storm caused
those is likely, not shown.

Reproduce (no the app code; the script is at the end): `python3 -I idle-stream-storm.py <host helper> <addr>.loki <dir> <pid in the SNApp's netns> 50 silent`

Theory, not verified: `Connection::flush_streams()` (`llarp/quic/connection.cpp`, from line 697) calls
`ngtcp2_conn_writev_stream` for every open stream, also with no data and no FIN. ngtcp2 then writes an
empty STREAM frame, which is ack-eliciting. Each received packet calls `io_ready()` (endpoint.cpp:173),
so each end answers the other's empty frame with its own. Likely fix: skip streams with nothing unsent
that are neither new nor waiting to send a FIN. Then rerun the G42 regression, with an idle stream in it.

## B. `tcp` is not idempotent under concurrent requests

Three `tcp` requests for one host:port in one write get three ports (three QUIC clients). The contract
(section 3) says one. The app now sends one at a time; the helper should still be fixed.

The three-tunnel run in the table above was quiet, so B does not cause A.

## C. Also seen, not investigated

The server daemon lost nearly all its paths at 17:31-17:42, 18:09-18:13 and 18:54-18:59 UTC ("Cannot
publish intro set because we only have 1 paths, but need 2"). The laptop's network was poor for part of
that time (its default route was the phone's USB tethering, on the phone's Wi-Fi), so this may be the
network, or A's load, and not a defect. The laptop's memory also ran low at 18:56 UTC.

## D. The tunnel drops ("peer silent") every few minutes on phones (2026-12-19; cause found and fixed 2026-12-20)

Found in the app's session with the 18:20 helpers (tree e7ef374, protocol 0.9.16-android.1, default 2 client
hops) and daemon 0dfcf5c60676 on the app's dev SNApp (2 hops), on two phones on the same home Wi-Fi:
Redmi Note 8 and Infinix X688B, both Android 11. Each ran the app's debug build:
one helper, one tunnel to the SNApp's port 80, carrying the app's WebSocket (heartbeat every 30 s) and its
HTTP requests. Nothing in this tree was changed.

The helper's log said the connection was lost with the peer silent (the `Connection::idle_expired` path,
see `progress.md` around the redial notes), the app's WebSocket dropped, and the helper redialled. Seen at:

| Time (local, UTC+3) | Phone | Network change before it? |
|---|---|---|
| 21:14:11 | Infinix | yes: Wi-Fi off for 20 s, back 4 s earlier (`network_changed` sent; expected) |
| 21:20:50 | Infinix | **no** |
| 21:23 | Redmi | **no** |
| 21:42-21:57 | both | none in 15 idle minutes (the Infinix's whole Wi-Fi averaged 4.3 kB/s) |

Effect on the app: a request in flight during the drop failed. A retry 5-6 s later went through, so the redial
is quick. The app now queues and retries its sends, so users no longer see this; the drops still cost a
WebSocket reconnect and delay messages.

Not known: why the peer went silent. Both phones were on mains power with the screen mostly on and the app
in the foreground; the Redmi was also running the Lokinet session's sleep test (`/data/local/tmp/sleeptest`)
at the time. The logcat buffer had rotated before the log was saved, so there is no helper log around the
two unexplained drops. The host WebSocket soak in `progress.md` (300 s idle, no disconnect) did not show
this, so it may need a phone, the 2-hop default, or longer than 300 s.

To reproduce: the app's debug build on a phone, or a WebSocket held through a phone helper with a heartbeat
every 30 s, for 20-30 min, with `logcat -G 8M` set first so the helper's log is kept.

Also seen, likely related, not investigated: a two-phone group **video** call through the SNApp's TURN relay
connected and ran without an ICE drop for about 2 minutes, but both phones showed the app's "Poor connection"
indicator throughout (a voice call earlier did not). G52's notes cover loss on sustained UDP streams; this
was after the G52 fix.


### Investigation (2026-12-20)

**Cause: the client was sending to an intro whose path the SNApp had already thrown away.** The dev
SNApp's log (warning level, UTC) shows it, for both unexplained drops:

| UTC (local −3 h) | SNApp |
|---|---|
| 18:18:19 | its path RX `9c1a4064…` fails the liveness check ("waited for 30.062s and path looks dead"); 15 s later (`PathReanimationTimeout` = 45 s after the last receive) the path is deleted |
| 18:20:20 – 18:20:49 | client packets arrive on that path id; every one is dropped ("no path for downstream message id=9c1a4064…", 17 times) |
| 18:20:50 | the Infinix's drop: 30 s of silence = the client's QUIC idle timeout |
| 18:24:38 – 18:25:14 | the same again on the same dead id (20 drops): the Redmi's drop |

It is the only dead path that ever received client traffic on the dev SNApp (37 drops, all in these two
windows). The chain:

1. A SNApp path fails its liveness check (no latency reply for 30 s). That is routine: 5–21 an hour on the
   dev SNApp and 4–14 an hour on the test SNApp yesterday, at scattered times (relay flakiness, not an
   outage). The SNApp deletes the path 15 s later.
2. The relay at the far end still holds its half of the path (transit hops live 20 min), and the intro on it
   stays in the introset that clients have cached (clients refresh it every 10 min; the intro is valid
   until the path's expiry).
3. A client moves onto that intro (G52 rotates to an intro on another relay every ~5 min and prefers the
   newest, so it can land on one the SNApp has just abandoned). Its packets reach the SNApp and are
   dropped, silently.
4. The client only gives up on an intro after `sendTimeout` = 10 s + 30 s = **40 s** with nothing
   inbound. The QUIC idle timeout (**30 s**) fires first: "peer silent", the tunnel drops the session and
   redials (5–6 s), and the app's WebSocket and any request in flight fail.

It fits the issue's observations: drops while the app was active, none in a 15-minute stretch, and two
phones hit minutes apart on the same intro. G52 likely makes it more frequent (more intro changes per
session), but upstream's order could land on a dead intro too.

Reproduction attempt: `tools/tunnel-hold.py` (the app's pattern: one tunnel, a WebSocket with a 30 s
heartbeat, short requests every 5–60 s) for 30 min on the Redmi and on the laptop against the test SNApp,
plus the app itself on both phones for 70 min: **no drop** (59/59 heartbeats, 50+ requests each). That is
expected: it needs a SNApp path death followed by a client choosing that intro within its remaining life.

### Fix plan

1. **SNApp (daemon), the main fix: keep a timed-out path until its normal expiry.** Today a path that fails
   the liveness check is deleted 45 s after its last receive. Keep it (state `timeout`, not used for
   sending, not in the introset) until its 20-min lifetime ends; if traffic arrives on it, it reanimates
   (upstream already has a "reanimated" state change; check that receiving actually moves it back to
   `established`, and add that if not). Cost: a few dead path objects in memory.
2. **Client (library): give up on a silent intro well before the QUIC idle timeout.** When we have sent
   since the last inbound packet and nothing has come back for 15 s, mark the intro bad and shift to
   another one (`MarkCurrentIntroBad` + `ShiftIntroduction`), keeping the convo tag so the QUIC connection
   survives. A healthy session always answers within ~11 s because the QUIC keep-alive pings every 10 s.
   Covers any intro that goes dark (relay drop, SNApp path loss), not only this case; the cost is a
   15–20 s stall instead of a drop.
3. **Logs:** say which check closed a QUIC connection (idle timeout vs. liveness probe) at warning level, so
   the next report is unambiguous. Today both end in the same "peer silent" line.

**Tests:**
- A deterministic reproduction: a test-only daemon switch that makes the SNApp drop one of its intro paths
  locally without telling the relay (exactly step 1), with a client held on that intro by
  `tunnel-hold.py`. Run it A/B: without the fixes (expected: drop after 30 s), with fix 1 (no drop: path
  reanimates), with fix 2 only (no drop: 15–20 s stall).
- The usual regression: e2e, outage, phone e2e, ASan freeze, WebSocket, concurrency.
- A 1–2 h run of the app on both phones against the dev SNApp after deploying, checking the SNApp log for
  "no path for downstream message".
- Fix 1 needs the daemon redeployed on the SNApp; fix 2 needs the helpers. They work independently, so
  either side alone helps.

### Fix as built (2026-12-20)

1. **Daemon, keep dead paths** (`llarp/path/path.cpp`): a path that fails the liveness check stays (state
   `timeout`, not used for sending) until its 20-min expiry and keeps sending a latency test every 20 s;
   any reply or inbound traffic moves it back to `established` ("reanimated"). `LOKINET_KEEP_DEAD_PATHS=0`
   restores upstream (delete 45 s after the last receive).
2. **Client, silent-intro shift** (`llarp/service/outbound_context.cpp`): if we have sent since the
   session's last receive (per convo tag, `Session::lastRecv`) and 15 s pass with nothing back, the client
   moves to an intro on another relay and keeps the convo tag. Remembered silent intros are skipped for
   5 min; a second silence after a shift moves on after 8 s. When the QUIC liveness probe (6 s) would
   close the connection, it first asks the session to shift ("nudge") and waits 10 s more.
   `LOKINET_SILENT_INTRO_SHIFT=0` turns it off. 10 s was too short: ACK-only sends get no reply, so it
   gave false shifts.
3. **Logs:** the QUIC idle timeout, the probe and the shift each log their own warning line.
4. **Test switch** `LOKINET_TEST_ABANDON_PATH=N` (daemon, tests only): every N s the SNApp abandons the
   path its last inbound data came on, without telling the relay.

**A/B (SNApp abandons the client's path every 120 s, 10 min per case, host client):**

| Daemon keeps dead paths | Client shifts | Result |
|---|---|---|
| no | no | **5 of 5 abandons dropped the connection** (4 probe, 1 idle timeout): bug reproduced |
| yes | no | 0 drops, 5 reanimations |
| no | yes (final) | 0 drops in 10 abandons over 2 runs; 8–15 s stalls |
| yes | yes (final) | 0 drops, 0–2 shifts |

Normal 15 min runs with both fixes: 30/30 heartbeats, 31/31 GETs, 1 shift.

**Regression (daemon 7a6f65deb6e8, helpers arm64 3110a51d3a48):** all builds 0 warnings; e2e 7 of 7;
outage PASS; Redmi e2e 7 of 7; ASan freeze 6 of 6, 0 reports; WebSocket, concurrency and push PASS;
Redmi tunnel-hold 20 min 39/39 heartbeats, 35/35 GETs, 1 shift, 0 nudges.

**Not yet done:** the 1–2 h run of the app on both phones against the dev SNApp (needs the new daemon
there and the new helpers in the app).

**Related, not covered:** the "Poor connection" indicator during the video call. Packets lost on a dead
intro would look like that, so re-check it after the fixes with a call-rate UDP trace through the dev SNApp.

## Reproduction script

`NETNSPID` is the pid of a process in the SNApp's network namespace (the app's dev SNApp:
`docker inspect -f '{{.State.Pid}}' app-dev-netns`). The SNApp serves plain HTTP on port 80.
Keep runs short: each one loads mainnet relays.

```python
# idle-stream-storm.py HELPER ADDR DATADIR NETNSPID SECS MODE(silent|keepalive): one tunnel, one connection left idle; prints what the server daemon receives
import subprocess,json,sys,time,threading,os,socket,base64,urllib.request
H,addr,dd,npid,secs,mode=sys.argv[1:7]; os.makedirs(dd,exist_ok=True)
p=subprocess.Popen([H,'--data-dir',dd,'--log-level','info'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open(dd+'.log','w'),text=True)
ready=threading.Event(); rep={}
def rd():
    for l in p.stdout:
        m=json.loads(l)
        if m.get('ev')=='state' and m['value']=='ready': ready.set()
        if 'id' in m: rep[m['id']]=m
threading.Thread(target=rd,daemon=True).start()
if not ready.wait(200): print('never ready'); p.kill(); sys.exit()
p.stdin.write(json.dumps(dict(id=1,op='tcp',host=addr,port=80))+'\n'); p.stdin.flush()
while 1 not in rep: time.sleep(.1)
q=rep[1]['local_port']
def rx(): return next((int(l.replace(':',' ').split()[1]) for l in open('/proc/%s/net/dev'%npid) if 'eth0' in l))
if mode=='burst':
    def get():
        try: urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:%d/x'%q,headers={'Host':addr}),timeout=90).read()
        except Exception as e: pass
    ts=[threading.Thread(target=get) for _ in range(12)]; [t.start() for t in ts]; [t.join() for t in ts]
k=socket.create_connection(('127.0.0.1',q),5);k.settimeout(90)
if mode=='keepalive':
    k.send(('GET /x HTTP/1.1\r\nHost: '+addr+'\r\n\r\n').encode()); print(mode,k.recv(400).split(b'\r\n')[0],flush=True)
elif mode=='silent': print('silent: connected, nothing sent',flush=True)
out=[];a=rx();t0=time.time();n=0
while time.time()-t0<float(secs):
    time.sleep(5); b=rx(); out.append('%d'%((b-a)/5120)); a=b; n+=1
    if False:
        m=b'["1","%d","phoenix","heartbeat",{}]'%n; mask=os.urandom(4); k.send(bytes([0x81,0x80|len(m)])+mask+bytes(x^mask[j%4] for j,x in enumerate(m)))
cpu=open('/proc/%d/stat'%p.pid).read().split(); print('  helper cpu s',(int(cpu[13])+int(cpu[14]))/100,'| daemon rx kB/s, 5 s samples:',' '.join(out),flush=True)
p.stdin.close()
try: p.wait(10)
except Exception: p.kill()
```
