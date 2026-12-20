# Call latency plan (2026-12-20; steps 1, 2 and 3A done on the Lokinet side, see "Status" at the end)

Issue: `ISSUE-call-latency.md`. A 1:1 call between two phones has a round trip of about **1,030 ms**
with 4–5 % loss. The target is under 400 ms one way (under 800 ms round trip) as a minimum, and
ideally under 300 ms round trip.

## Where the time goes

**The route.** Audio goes from phone A to the TURN server on the SNApp, then from the SNApp to phone B.
A client's 2-hop path to a SNApp ends *at* the SNApp's intro relay I, which is also the last hop
of the SNApp's own 2-hop path:

```
phone A → C1 → I ← S1 ← SNApp/TURN → S1' → I' ← C1' ← phone B
          client path  SNApp path     SNApp path  client path
```

(Correction: the first version of this plan counted 4 relays per leg; it is 3.) So one way, the
call crosses **6 relays**. Each leg's round trip is our path's latency to I plus the SNApp's path
latency from I, which the SNApp advertises in the intro. The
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
| Today | 6 | ~1.0 s | — |
| A. Phone to phone over Lokinet (no TURN leg) | 3 | ~0.4 s (measured, see Status) | Bigger change, see below |
| B. SNApp on 1 hop | 4 | ~0.75 s | Its intro relays learn the server's IP |
| C. Client on 1 hop (calls only or always) | 4, or 2 with B | ~0.75 s / ~0.5 s | The first relay sees both the phone's IP and which intro it talks to; weaker client anonymity |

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

## Status (2026-12-20)

**Step 1 (logging)** is done. Every 20 s, an active session logs `route: intro X remote R ms + ours O
ms = ~T ms rtt; N path(s) to it`. The estimate matched the measured call-rate round trip to within
a few ms (624/624, 529/536).

**Step 2 (client and SNApp)** is done, each part behind a switch:
- **Choose intros by latency (`LOKINET_LATENCY_CHOICE`):** the client probes the 3 intro relays
  with the lowest advertised latency, one path each. It moves when another relay's *whole* round
  trip is lower by 15 % and 50 ms, then keeps 3 paths to the chosen intro with different first
  hops, and sends on the fastest. Rotation stays on a fast intro rather than moving to a much
  slower one.
- **Two upstream behaviours fixed along the way:**
  - **Constant moving:** the session moved to the pre-selected "next" intro whenever a path to it
    was built, so it left the fastest intro about 20 s into every session.
  - **Wrong intro:** with no path to the current intro, it took the intro of one of *our* paths,
    so frames went to the wrong path.
- **SNApp publishes only fast intros (`LOKINET_FAST_INTROS`):** it leaves out intros slower than
  twice its best and 200 ms more, keeps at least 2, and builds up to 2 replacements.

**Step 3 option A (direct calls)** is done on the Lokinet side: the helper's `udp_peer` op and
`lokinet_set_reachable()`. Two problems turned up in testing:
- **Crossing sessions:** if both sides dial, each refuses the other's inbound session. So only the
  lower address dials.
- **Stuck repeat lookups:** a repeat introset lookup within 5 s was silently folded into a lookup
  that had already failed, so the dial waited 30 s. It now fails at once, and the helper retries
  after 6 s.

The app side is described in the note handed to the app.

**Measured** on the laptop's Wi-Fi: 160-byte packets every 20 ms for 3 minutes, against the test
SNApp, median round trip per run:

| Route | Runs | Median per run | Average |
|---|---|---|---|
| One leg via the SNApp, old choice | 6 | 477–898 ms | ~650 ms |
| One leg via the SNApp, latency choice | 6 | 464–541 ms | ~496 ms |
| Direct client to client (`udp_peer`) | 3 | 325–455 ms | ~400 ms |

A call through the SNApp is two legs: about 1.3 s before and 1.0 s now on this laptop. A direct
call is one client-to-client round trip, about 0.4 s. Loss was 0–2.6 % in steady state. Some runs
had a set-up gap (direct: up to 22–38 s before the caller found the answerer; being worked on) or
a few seconds of spikes from relay link timeouts.

**Regression (daemon 0f54bd9130ce, arm64 helper 49315eaedc02):** all builds had 0 warnings.
- **Light regression:** e2e 7 of 7 and outage, both passed.
- **Direct runs:** release ×2 had 10.1 % and 1.7 % loss, both at about 510–530 ms median. The
  loss in the first came in the first 30 s, plus jitter bursts. ASan ×1 had 0.1 % loss and 0
  reports.
- **Via the new SNApp ×2:** 600 ms and 499 ms median, loss 1.9 % and 0.4 %. The SNApp left out
  intros of 566–923 ms.
- **Other checks, all passed:** ASan freeze 6 of 6 with 0 reports; WebSocket; concurrency; push.
- **Issue D (abandon every 120 s, shift only):** 5 shifts, 0 connections lost.
- **Redmi, 20 minutes:** 40 of 40 heartbeats, 38 of 38 requests, route about 416 ms.

The direct dial now connects within 1.3–2.5 s; the first try fails fast if the answerer isn't
published yet.

**Open:**
- **Phones:** not yet measured, which needs the app's changes for direct calls.
- **Jitter:** bursts of 1–2 s round trip lasting a few seconds, with the route unchanged.
  Queueing at a relay or in the link; not investigated.
- **Option B:** still the owner's decision.
