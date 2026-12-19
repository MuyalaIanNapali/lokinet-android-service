# Phase 6 end-to-end results

Lokinet 0.9.16-android.1 on mainnet. Server: patched daemon in Docker (`contrib/server/`), test SNApp
`pi5cg419si4f8kgm9jxjdqi7fe849zwuikj6m8fthaagmkbnppoo.loki` with HTTP (18080), TCP echo (18081) and
UDP echo (7000). Clients: `lokinet-probe` and the helper on host, and the arm64 helper on a
Galaxy A35 (Android 17) over `adb`.

Uplink for every run from 2026-11-23 19:00 on: the laptop routes through the phone (USB tether,
baseline ping to 1.1.1.1 ≈ 175 ms), because its RTL8852BE Wi-Fi adapter jams under this traffic
(G28 note). Earlier runs used the laptop's Wi-Fi (≈ 60 ms). The plan asks for 3 samples at
different times of day per item; where only one sample exists it is marked "1×".

Raw logs: `~/AndroidStudioProjects/lokinet-test-runs/`.

## Host checks (6.4)

| # | Check | Result | Run |
|---|-------|--------|-----|
| 1 | ready | warm data dir 1.3–3.5 s typical (12.6 s once); cold up to minutes (G12) | many |
| 2 | GET (plain HTTP; TLS not set up on the test SNApp) | PASS; first byte 4–7 s on a new tunnel, then 1.2–2 s | e2e |
| 3 | 1 MiB download | PASS; 25–60 s (≈ 0.15–0.3 Mbit/s single stream) | e2e, phone |
| 4 | 100 requests on one tunnel port (fresh TCP each; backend is HTTP/1.0) | PASS 100/100, median 2.11 s, p95 5.47 s, 1× | helper-e2e |
| 5 | 16 parallel 1 MiB downloads | PASS 16/16 in 299 s, 0.43 Mbit/s aggregate, 1× | helper-e2e |
| 6 | WebSocket echo + 5 min idle | not run (no WebSocket backend); idle 5 min then GET on the same tunnel: PASS | helper-e2e |
| 7 | port not in `quic-listen` | PASS, refused (connection closed in 6–9 s) | e2e |
| 8 | UDP 200 × 160 B | PASS most runs (0–4 % loss; 12–17.5 % in two runs on a loaded path); median RTT 580–1130 ms at hops 4/4 | e2e |
| 9 | UDP 100 × 1200 B | PASS (MTU fits); loss 0–10 %; median 730–1230 ms at hops 4/4 | e2e |
| 10 | TURN via relay | not run (no coturn on the test SNApp) | — |
| 11 | SNApp restart, then request on the same port | PASS: 36 s (after the G29 session-forget fix; 102 s before) | helper-e2e |
| 12 | `network_changed` mid-download, then retry on the same port | PASS: 10.6 s; the in-flight download also completed | helper-e2e |
| — | 150 s server network outage, then request | PASS in every run since G26 (first request after reconnect sometimes fails, the second works) | g26-recovery |

## Device checks (6.5), Galaxy A35, helper on device, Wi-Fi

| Check | Result |
|---|---|
| hello / ready | ready in 3–8 s (warm data dir) |
| 5 GETs on one tunnel port | 5/5; first 5–8 s, then 1.3–2.6 s |
| 1 MiB GET | 25–54 s |
| 1 MiB echo (both ways, data compared) | 28–41 s, data matches |
| close + reopen | PASS |
| stdin EOF → exit | 1–2 s |
| UDP (`lokinet-probe` on device, 4/4 hops) | 160 B: 1 % loss, median 601 ms; 1200 B: 1 % loss, median 807 ms; one 160 B run 15 % loss |
| UDP, 2 server hops | client 2 hops: 0 % loss, median 443 ms (min 357); client 4 hops: 0 % loss, median 597 ms |
| Phone baseline RTT to 1.1.1.1 | ~175 ms (same uplink the laptop tethers through) |
| mobile data (LTE, Galaxy A35) | e2e 20/21 (one SNApp-side stale intro); UDP 0-0.5 % loss, median 842-1218 ms; 30 min soak 368/368 GETs; Wi-Fi/mobile switches recovered in 11-48 s (4/4) |

Of 5 full phone runs, 4 passed 7/7; one lost echo-1m and reopen when the phone's own lokinet path
died (fast failure as designed, G29).

## Path length (6.6), 1× each, USB tether uplink

| Server hops | Client hops | UDP loss | UDP RTT min / median / p95 (ms) | GET first byte, then the rest |
|---|---|---|---|---|
| 4 | 4 | 4 % | 979 / 993 / 1057 | 7.0 s, then ~1.2 s |
| 4 | 2 | 4 % | 442 / 737 / 846 | 4.0 s, then ~1.5 s |
| 2 | 4 | 0 % | 441 / 459 / 510 | 4.1 s, then ~1.1 s |
| 2 | 2 | 0 % | 385 / 397 / 419 | 4.6 s, then ~1.1 s |
| 1 | 4 | 0 % | 390 / 403 / 422 | 5.8 s, then ~1.5 s |
| 1 | 2 | 1 % | 383 / 397 / 614 | 3.1 s, then ~0.9 s |
| any | 1 | — | fails ("no first hop candidate") | fails |

- Client hops 1 can't reach a SNApp in 0.9: the single hop must be both a connected first hop and
  the SNApp's intro router.
- Server hops dominate. 4 → 2 on the server halves the RTT; below 2 gains little here.
- About 175 ms of every number is the tether uplink itself.

## Soak (6.7), host helper, 2 h, USB tether uplink (1124-0138)

| Item | Result |
|---|---|
| Helper alive after 120 min | yes |
| GET every minute on one tunnel port | 113/120; all 7 failures at minutes 54–60 (G32, server side, see below) |
| UDP stream min 10–30 (160 B / 20 ms) | 58 864 / 59 611 echoed (1.3 % loss), median RTT 640–760 ms |
| SNApp `docker restart` at min 60 | first OK GET +1 min |
| `network_changed` at min 90 | first OK GET +0 min |
| RSS | 19.6 MB (min 15) → 23.9 MB (min 90), then flat to min 120 (23.8 MB) |
| Open fds | 59–60 throughout |

At minute 54 a SNApp path died and the client's session idled out, as designed (G29). Redials then
reached the SNApp ("auth okay") but its QUIC replies went out on the client's old, dead convo tag, so
every handshake timed out until the restart at minute 60. Fixed on the server (G32).

Re-test, `tools/g32-retag.py`: drop the client's session while the SNApp stays up.
| Mode | Result |
|---|---|
| `stop`: helper frozen 45 s (like a phone in deep sleep), G32 + G33 daemon | 4/4, first OK GET 30–33 s after resume |
| `stop`, G32 only | the SNApp crashed on the resumed client's first stale QUIC packet (G33, fixed since) |
| `net`: SNApp network cut 45 s, G32 only | 2/3 within 180 s; the SNApp itself needs 2–4 min to re-link and republish after a network loss |

### Repeat soak with the G32 + G33 SNApp (1124-0424-g33)

| Item | Result |
|---|---|
| Helper alive after 120 min | yes |
| GETs | 117/120 (minute 60 = the restart itself; single misses at 66 and 81) |
| UDP stream | 1.8 % loss |
| Restart / network_changed | +1 min / +0 min |
| fds | 60 |
| RSS | 23.8 → 30.2 MB (+27 %, over the 25 % limit): grows in steps at events, flat between them |

RSS follow-up, forced session drops (`g32-retag.py stop`, 45 s freeze each):

| Where | Drops | RSS | Recovered |
|---|---|---|---|
| host, default glibc | 20 | 16.8 → 29.8 MB, still rising | 20/20 |
| host, `MALLOC_ARENA_MAX=1` | 8 | 15.4 → 18.2 MB, flattening | 8/8 |
| phone (Android allocator) | 12 | 11.7 → 14.6 MB peak, 13.5 MB at the end | 12/12 (11 × 30–32 s, 1 × 166 s) |

Endpoint containers stay bounded throughout (temporary counters: 1 remote session, 0 dead, 1 convo
tag, 4–10 paths). Arena fragmentation probably explains much of the host growth, but a leak is NOT
ruled out: with one arena, live heap still rose from ~3.1 to ~4.5 MB over 8 drops, and the default
run's other arenas were not measured. The phone rose 11.7 → 14.6 MB before easing to 13.5 MB (12
drops only). **The repeat soak's RSS check failed and stays failed.** Follow-up: with G34 + G35, 60 forced drops over an hour levelled off after ~20 min (25.1–28.6 MB in sampled rounds, final 27.2), so the ramp is bounded; dropped paths are kept for 20 min.

### 2 h soaks, 2026-11-24/25

| | ASan, host (`soak-asan-1124-1245`) | Phone, release (`soak-phone-1125-0037`) |
|---|---|---|
| Result | PASS | PASS |
| GETs | 119/120 (restart minute) | 117/120 (restart minute; minutes 53-54) |
| UDP through the helper | 1.9 % loss | 3.2 % loss (worst minutes 14 % and 12 %); per-minute median 524-1010 ms, via `udp-bridge` and USB |
| SNApp restart / network_changed | +1 min / +0 min | +1 min / +0 min |
| Memory 15-45 min -> last 30 min | not meaningful | 13.3 -> 13.6 MB (RSS + swap) |
| fds | 54 -> 58 | 48 -> 48 |
| Sanitizer reports | 0 | n/a |
| CPU | n/a | ~60 % of a core during the UDP stream; 4-8 % otherwise |

Minutes 53-54 on the phone: at 01:30 the phone and the SNApp (which reaches the net through the same
phone) both reported their paths dead, so it looks like a shared uplink outage, not a Lokinet fault
(inferred, no packet capture). Recovered by minute 55 without help.

### Reconnect after a 45 s client freeze (redial retries + liveness probe)

| Where | Before | After |
|---|---|---|
| laptop | ~30 s typical (20 rounds, one 163 s) | median 13.5 s (10 rounds: nine 10–15 s, one 37 s) |
| phone | 30–32 s (11 of 12 rounds, one 166 s) | median 11 s (10 rounds: eight 11–12 s, then 27 and 35 s) |

## Not yet measured
- Repeats at other times of day (only 1× for most rows).
- Phone on mobile data; carriers that block UDP.
- Reconnect time after a real Wi-Fi ↔ mobile switch on the device.
- Idle traffic per hour, CPU at a 1 Mbit/s UDP stream, RSS.
- 2 h soak on the phone itself (the host soak's RSS figure is glibc-skewed).

## 2026-11-26: Phase 6 remaining work (plan §6.9)

| Check | Result |
|---|---|
| R1 idle traffic, host helper in its own container (one tunnel + one idle open connection + one UDP relay) | before G47: 11.5 MB/h down, 9.6 MB/h up, 0.7 % of a core; after G47 (explore every 60 s once the nodedb is full): 6.5-7.2 MB/h down, 6.0-6.9 MB/h up, ~0.6 % |
| R1 CPU at 1 Mbit/s UDP (1200 B every 10 ms through the helper relay, host) | 17-23 % of a core; 84-99.8 % echoed in 30-60 s runs; interface ~2.4-2.75 Mbit/s each way (~2.5x payload) |
| R4 WebSocket echo (check 6), helper tunnel | PASS: 1000 echoes in 16.8 s (50 in flight), 300 s idle, 1000 more in 18.5 s, no disconnect |
| R5 TURN (check 10), turnutils_uclient through the helper's UDP relay to coturn on the SNApp | PASS: allocation, 18/20 relayed back, RTT ~660 ms |
| R6 link keepalive (G40) | every 5.00 s on quiet links after the fix (was never) |
| R10 2/2 hops (decided 2026-12-19), 160 B UDP echo, 3 x 200 | laptop median 505 / 573 / 555 ms; Redmi Note 8 494 / 523 / 766 ms; loss 0-1.5 %; access RTT ~28 ms |
| G48 frame MAC (Redmi, call rate) | 34-36 % vs 38-44 % of a core without; compatible both ways with older peers |
| G48 inline work (Redmi) | call rate 47 % vs 82-107 %, 1 Mbit/s 64 % vs 139 % of a core |
