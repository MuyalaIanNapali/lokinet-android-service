# Phase 6 go/no-go (6.8), 2026-11-24

Criteria from `07-phase6-server-and-end-to-end.md` §6.8, with the evidence. Raw numbers are in
`e2e-results.md`; logs in `~/AndroidStudioProjects/lokinet-test-runs/`.

| Criterion | Result | Verdict |
|---|---|---|
| TCP and UDP both work from a physical device | Galaxy A35, arm64 helper and `lokinet-probe` on device: TCP GET / 1 MiB down / 1 MiB echo pass (phone runs 7/7); UDP echo 160 B and 1200 B pass (0–1 % loss typical, one 15 % run) | **met** |
| UDP median RTT under about 300 ms | best on device **443 ms** (2 server hops, 2 client hops); default 4/4: 600–810 ms device, 540–990 ms host | **not met** |
| Soak passes | Required runs: **ASan (host, 2 h) pass** (0 reports, 119/120 GETs; its build predates G36 and the final G35 change; leak detection off) and **phone (2 h, current build) pass** (117/120 GETs: the restart minute plus two during an outage both ends shared; memory 13.3 -> 13.6 MB incl. swap, fds 48). Earlier host release runs: soak 1 had a 7 min outage (G32, fixed); **soak 2 failed its RSS check (+27 %, limit 25 %) and has not been repeated** since G34 | **met for the required runs; host release RSS failure not retested** |

**Strictly by the plan: no-go on latency.** The required ASan and phone soaks now pass; the host release RSS failure stands until it is rerun.

## Where the latency goes
- Access link: the phone's own RTT to 1.1.1.1 is ~175 ms on this network (the laptop, tethered
  through it, sees the same). That is more than half the 300 ms budget before Lokinet does anything.
- Lokinet path: an onion round trip crosses client hops + server hops of relays (mostly in Europe)
  twice. At 2/2 hops this adds ~270 ms over the access link; at 4/4 about 450–800 ms.
- Server hops dominate (host matrix): 4 → 2 server hops halves the RTT; going below 2 gains
  little. Client hops 1 can't reach a SNApp at all in 0.9.

## Options
1. **Accept for non-real-time use, shorter paths for real-time.** Run the app's SNApp at 2 server
   hops and clients at 2 hops for the UDP/call path. ~400–450 ms median on this network; a lower-RTT
   access network would land nearer 300 ms (the Lokinet share at 2/2 is ~270 ms). Cost: 2+2 hops is
   weaker anonymity than 4+4 (server location protection drops to 2 relays).
2. **Two path lengths in one app.** Messaging and file transfer (TCP, latency-tolerant) at the
   default 4/4; calls (UDP) through a second endpoint/context at 2/2. Needs a second context or
   per-session hop config, not in the current helper contract.
3. **TURN-TCP.** Doesn't help latency; it adds head-of-line blocking on top of the same path. Only
   useful where carriers block UDP (not yet measured; needs a mobile-data run).
4. **VpnService mode.** Changes how traffic enters Lokinet, not the path. Same latency.
5. **Calls outside Lokinet** (direct WebRTC with Lokinet only for signalling). Meets the latency
   target, but exposes IP addresses between call peers; a product/privacy decision.

## Update 2026-11-26 (plan §6.9, R1-R12)
Since this was written: G32-G48 found; G32-G46 fixed, G47 part fixed, G48 open. Relevant to the verdict:
- **Mobile data (LTE, A35): works.** e2e 20/21 (the one failure was a stale intro on the SNApp side), UDP not blocked by this carrier (0-0.5 % loss, median 842-1218 ms), 30 min LTE soak 368/368 GETs, Wi-Fi <-> mobile switches recovered in 11-48 s (4/4, after G44).
- **Server recovery after a network change or outage** (was 2-4 min): fixed (G44, G45): ~40 s after an address change, 8-27 s after a 60 s outage.
- **Idle stream storm** (G46, an idle open connection flooded ~1000 packets/s): fixed; likely why the owner's Wi-Fi throttled the laptop while Lokinet ran (R3 checks this).
- **WebSocket (check 6) and TURN (check 10): pass** through the helper.
- **Idle traffic** per client: 11.5/9.6 MB/h before G47, 6.5-7.2/6.0-6.9 MB/h after (down/up); more to cut (R12).
- **Phone CPU:** idle helper 3.2 % of a core; a 1 Mbit/s UDP stream takes 98 % of a core on the A35 (G48, open; host 17-23 %). Matters for calls/video and battery (R9).
- **Host release soak: passes** (2 h, RSS +1 %).
- **New risk (G49):** on the owner's Wi-Fi a sustained Lokinet UDP flow (a call) gets the whole device throttled within ~13 min (laptop ping 58 ms -> 70-89 s, 40-50 % loss), clearing ~5 min after it stops. Calls over Lokinet may be unusable on networks that shape P2P/VPN-like UDP; this weighs on option 5 (calls outside Lokinet) and on a TCP fallback.
- **R10 decided 2026-12-19: 2 client + 2 server hops** (option 1). Applied: helper defaults to 2 hops (`--hops`), SNApp at 2. Measured on the current network (laptop ping to 1.1.1.1 ~28 ms; `r10-latency-2x2.txt`, 3 x 200 x 160 B each): **laptop median 505 / 573 / 555 ms, Redmi 494 / 523 / 766 ms**, loss 0-1.5 %. Better than 4/4 (0.6-1 s) but still ~0.5 s: the 300 ms target is not met at 2/2 on this network either; almost all of it is the relay round trip (relays mostly in Europe).
- **Latency criterion unchanged:** still not met at 4/4 hops; the decision (R10, options below) is still the owner's.

## Not yet covered (do not change the verdict, but should be closed before release)
- Mobile data on the device: done 2026-11-26 (above); other carriers not tested.
- Measurements at other times of day (most rows 1×).
- Idle traffic per hour; CPU at a 1 Mbit/s UDP stream.
- Phone in deep sleep: not tested (the soak ran on USB power). The G36 clock fix and the G37 watchdog fix passed a real 45.8 min laptop suspend (`suspend-1125b`, one wake after the G37 fix): the SNApp published +5 s after the wake, the open tunnel answered +10 s, a fresh helper +66 s.
- Phone CPU: ~60 % of one core during a 160 B / 50 per s UDP echo stream; 4-8 % of a core otherwise (one GET per minute). Not optimised, battery cost not measured.
- TURN via relay and WebSocket: done 2026-11-26 (pass).
- The SNApp took 2–4 min to come back after losing its own network: fixed 2026-11-26 (G44, G45).

## Recommendation
Option 1 now (it is a config change, no code), with option 2 as the follow-up if 4-hop anonymity is
wanted for messaging. If voice must be under 300 ms on typical mobile networks here, only option 5
gets there, at a privacy cost. Decision needed before Phase 7.
