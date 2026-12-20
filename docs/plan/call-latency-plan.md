# Call latency plan (2026-12-20)

Issue: `ISSUE-call-latency.md`. A 1:1 call between two phones has a round trip of about **1,030 ms**
with 4–5 % loss. The target is under 400 ms one way (under 800 ms round trip) as a minimum, and
ideally under 300 ms round trip.

## Where the time goes

**The route.** Audio goes from phone A to the TURN server on the SNApp, then from the SNApp to phone B.
Each of those two legs crosses one client path (2 relays) and one SNApp path (2 relays):

```
phone A → C1 → C2 ─→ I(=S2) → S1 → SNApp/TURN → S1' → S2' ─→ C2' → C1' → phone B
          client path     SNApp path                SNApp path     client path
```

So one way, the call crosses **8 relays and 10 links**, and a round trip crosses 20 links. The
issue's numbers fit this: each leg's round trip (410 ms and 620 ms) adds up to the call's 1,030 ms,
and TURN adds nothing measurable.

**Path round trips we already have.** The "built latency" in the logs is the round trip to the
path's last relay, including setup work, so it overstates slightly:

| Paths | Count | Min | p25 | Median | p75 | Max |
|---|---|---|---|---|---|---|
| Redmi client, 2 hops (issue D run) | 67 | 0.16 s | 0.23 s | 0.29 s | 0.32 s | 0.51 s |
| Laptop clients, 2 hops (issue D runs) | 198 | 0.18 s | 0.24 s | 0.32 s | 0.42 s | 0.82 s |
| Test SNApp, 2 hops | 651 | 0.18 s | 0.37 s | 0.46 s | 0.58 s | 1.66 s |

A leg's round trip is roughly the client path + the SNApp path + the link between their last
relays. With median paths that's about 0.75 s, which matches the slower legs measured in earlier
UDP tests (600–900 ms). With the fastest quarter of paths it's about 0.45 s. **The spread is large,
and today nothing picks the fast paths:**
- **Intro choice ignores latency.** The client picks which SNApp intro (relay) to use by
  newness, and since G52 it moves to a *different* relay at each 5-minute rotation, also chosen by
  newness. Each intro carries the SNApp's measured path latency (`Introduction::latency`), but
  nothing reads it when choosing.
- **The client's own path to an intro** is the lowest-latency one only among the paths that
  happen to exist; it usually builds one.
- **Hop selection is random**, so a slow first or second relay stays until the path expires
  (20 minutes).
- **The SNApp publishes every path as an intro**, including slow ones.

This also answers part of question 1 in the issue. The Infinix (about 620 ms) and the Redmi (about
410 ms) most likely just drew different relays. Rotation makes that a lottery that's redrawn every
5 minutes. Step 1 confirms it.

## Plan

### Step 1: measure (answers issue questions 1, 2 and 4)

1. **Logging** (info level, rate-limited): every 20 s while a session carries traffic, log
   - the remote intro in use (relay, SNApp's advertised latency),
   - our path to it (relays, measured latency),
   - our reply intro,
   - the session's RTT estimate (`endpoint.cpp` already computes `rttEstimate`).

   Also log the same on intro shifts and path rebuilds.
2. **`tools/call-latency.sh`**: a 20 ms, 160-byte UDP echo (call rate) through the helper to the
   SNApp's echo port, recording each packet's RTT and loss, alongside the helper log. It runs on
   the laptop and on both phones at once. The output is a per-second RTT and loss timeline with
   intro shifts and path changes marked.
3. **Runs:** 15 minutes each:
   - both phones at the same time, then again with the phones swapped;
   - each with intro rotation on and off (`LOKINET_INTRO_ROTATE=0`).

   This tells whether the gap between phones follows the relays or the phone, how much rotation
   costs, and whether the loss bursts line up with shifts or rebuilds.
4. **Our own processing:** on the laptop, timestamp a packet at the helper's loopback socket, on
   leaving the event loop, and on the way back. The expected result is under 10 ms per direction,
   which would put essentially all of the time in the relays.

### Step 2: choose fast paths (client and server code, no protocol change)

Each change has its own `LOKINET_*` switch so it can be A/B tested, like the earlier fixes.

1. **Choose intros by latency.** Rank the SNApp's intros by advertised latency. Skip intros
   much slower than the best (for example, more than 1.5× the best and more than 100 ms slower).
   G52's rotation still moves to a different relay, but picks the fastest one instead of the newest.
2. **Keep the fastest of several paths to the intro.** Build 2–3 paths to the chosen intro.
   `GetPathByRouter` already sends on the one with the lowest measured latency, and the slow
   ones are simply not used.
3. **Reply intro.** Tell the SNApp to reply over our lowest-latency path, not just any established
   one, so the return direction is fast too.
4. **SNApp side** (server, same patch):
   - build a few more paths than it publishes;
   - publish only the fastest as intros;
   - replace a path whose latency is well above the others instead of waiting for it to expire.
5. **Don't rotate a healthy call.** While a UDP flow is active, the 5-minute rotation only moves
   if the candidate is clearly faster, or if the current intro is losing packets or has gone
   silent (issue D). G52's loss fix stays, because a lossy intro still gets left. When a call
   must move, it keeps sending on the old path until the new one is ready (make before break), to
   cut the loss burst at the switch.

**Expected:** each leg moves from about the median towards the fastest quarter, from roughly
0.5–0.6 s to roughly 0.4 s. The call round trip would go from about 1.03 s to about 0.75–0.85 s.
That's better, but probably still not under 800 ms reliably. The path count is the limit.

### Step 3: fewer relays per call (needs your decision)

These are the only ways to reach about 400 ms or less, and each one trades something.

| Option | Relays one way | Expected call RTT | Cost |
|---|---|---|---|
| Today | 8 | ~1.0 s | — |
| A. Phone to phone over Lokinet (no TURN leg) | 4 | ~0.4–0.6 s (~0.35 s with step 2) | Bigger change, see below |
| B. SNApp on 1 hop | 6 | ~0.75 s (~0.6 s with step 2) | Its intro relays learn the server's IP |
| C. Client on 1 hop (calls only or always) | 6, or 4 with B | ~0.75 s / ~0.5 s | The first relay sees both the phone's IP and which intro it talks to; weaker client anonymity |

**A, direct calls (recommended).** Phone A sends straight to phone B's `.loki` address instead of
through TURN on the SNApp:
- It halves the relays without weakening anyone's anonymity: each side still has 2 hops.
- **What it needs:**
  - **Publishing:** a phone in a call publishes an introset while the call lasts. R12 turned
    publishing off for clients by default; this only turns it back on during a call.
  - **Helper:** a new op to accept inbound UDP on its `.loki` address and deliver it to a loopback
    port.
  - **App:** WebRTC runs over that loopback pair instead of relay-only ICE to TURN. The `.loki`
    addresses are exchanged through the existing signalling.
  - **Fallback:** keep TURN through the SNApp for when the direct route fails.
- **Exposure:** each side learns the other's ephemeral `.loki` address. A new identity per
  session keeps that unlinkable.
- **Process:** this needs a contract change agreed with the app, so it gets its own design note
  before any code.

**B** is the cheapest change, one config value on the server, if hiding the server's IP isn't
a requirement. **C** goes against the 2/2-hops decision (R10), and I'd only consider it after A.

### Step 4: tests

- **Each step 2 change:** A/B it with `tools/call-latency.sh`, 15 minutes per case on the laptop and
  both phones. Report the median, p90 and loss, and the spread between phones.
- **After step 2:** the usual regression (e2e, outage, phone e2e, ASan freeze, WebSocket,
  concurrency, push, issue D A/B with the abandon switch), plus a real call on the two phones
  reading `remote-inbound-rtp` as in the issue.
- **Step 3:** whichever option you choose gets its own test plan.

## Order and decisions

1. Step 1 now. It's measurement only and changes no behaviour except extra info logs.
2. Step 2, one change at a time, keeping each one that helps.
3. **Decisions for you, before step 3:**
   - Should I design direct calls (A) with the app?
   - Is the server's IP allowed to be known to its intro relays (B)?
