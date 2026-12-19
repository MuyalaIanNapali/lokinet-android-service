# Issue from the app's session: idle streams flood the network

Found 2026-11-25 with helper 14:56 and daemon 14:54, while testing the app on a Galaxy A35 and then without
The app on the laptop. Nothing in this tree was changed; this file is the only thing added.
Status: **A fixed 2026-11-26 (finding G46); B fixed 2026-11-26 (per-destination lock in the helper, test `tools/helper-concurrent.py`); C not investigated (see `progress.md`: G44/G45 and the Wi-Fi throttling cover similar symptoms).**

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
