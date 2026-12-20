# Call latency over Lokinet: about 1 s round trip (2026-12-20, open; plan in docs/plan/call-latency-plan.md)

Reported from the app's session. Nothing in this tree was changed.

**Summary.** A 1:1 voice call between two phones over Lokinet has a round-trip time of about **1,030 ms**
(about 515 ms one way, before the receiver's jitter buffer), with about **4–5 % packet loss**. The app's plan
expected roughly 600 ms; usable conversation wants under 400 ms one way, ideally under 150 ms. The time is
almost all Lokinet path latency: each phone's round trip to the SNApp, added together.

## Setup

- **Builds:** helpers from d3e699f (issue D / G53: arm64 3110a51d3a48), daemon 7a6f65deb6e8 on the app's dev
  SNApp. Default hops: 2 on the client, 2 on the SNApp.
- **Phones:** Redmi Note 8 (caller) and Infinix X688B, both Android 11, both on the same home Wi-Fi, mains
  power, screen on, app in the foreground.
- **Call path:** each phone's WebRTC sends UDP to a loopback port on its helper, which carries it over Lokinet
  to coturn inside the SNApp's network namespace (relay-only ICE). So the audio crosses Lokinet twice:
  phone A → SNApp (TURN) → phone B. Both phones had one helper and one tunnel each.
- **Time:** 2026-12-20, about 08:20–08:30 local (UTC+3).

## Measurements

### Inside the call (WebRTC `remote-inbound-rtp`, audio)

`roundTripTime` and `fractionLost` read every 2 s for 90 s, about 4–5 minutes into the call, on both phones
at once (read with a debugger breakpoint that paused only the app's stats thread; media runs in native code
and was not affected).

| Phone | Samples | RTT median | p90 | min | max | Loss avg | Loss max |
|---|---|---|---|---|---|---|---|
| Redmi | 38 | 1,032 ms | 1,080 ms | 1,004 ms | 1,143 ms | 4.2 % | 39 % (one sample) |
| Infinix | 38 | 1,023 ms | 1,053 ms | 1,007 ms | 1,194 ms | 4.6 % | 25 % |

Call setup: ringing 3 s after dialling, media connected 13 s after answering.

### Each phone's own path to the SNApp (HTTP through the helper's loopback TCP port)

| Phone | Method | Time | Implied RTT |
|---|---|---|---|
| Redmi | `curl`, second request on a kept-alive connection (8 runs) | 407–457 ms | **~410 ms** |
| Redmi | new connection per request (`curl`, 8 runs; `nc`, 6 runs) | 811–903 ms (one 1,304 ms) | ~2 RTT |
| Infinix | new connection per request (`nc`, 6 runs; no `curl` on this phone) | 1,238–1,298 ms (one 1,940 ms) | **~620 ms** |

Server processing is negligible (the dev server answers 401 at once). The sum of the two paths,
410 + 620 ≈ 1,030 ms, matches the call's RTT: TURN adds nothing measurable, so **the call RTT is the two
phones' Lokinet RTTs to the SNApp added together**.

A new TCP connection through the helper costs about 2 RTT before the first response byte (stream open, then
request), on top of the TCP handshake to loopback.

## Effects seen in the app

- One-way audio delay of about 515 ms plus the jitter buffer: people talk over each other.
- The app's quality monitor marks a call bad above 1.0 s RTT, so every call through Lokinet shows "Poor
  connection" all the time. This explains the indicator noted in issue D's last paragraph
  (`ISSUE-idle-stream-storm.md`): it is latency, not loss. Video steps down above 0.6 s RTT, so video calls
  run at reduced quality throughout. (The app will adjust its thresholds; that does not change the latency.)
- Loss of 4–5 % on audio is audible but tolerated by Opus; the occasional 25–39 % sample shows bursts.

## Questions for this tree

1. Why does the Infinix see ~620 ms and the Redmi ~410 ms on the same Wi-Fi to the same SNApp? Is it the
   relays chosen (path selection, intro rotation from G52), or the phone? Repeat runs swapping which phone
   calls, and logging the chosen paths and their measured latency, would tell.
2. How much of each ~410–620 ms is relay hops versus the client's own processing (event loop, packet
   batching, the loopback UDP hop)? A per-hop latency breakdown from the path latency tests would show it.
3. Can the client prefer low-latency paths and intros for a session that carries UDP (calls)? For example:
   pick the intro with the lowest measured path latency, build several paths and keep the fastest, or
   keep a call's session from rotating intros mid-call.
4. What do the 25–39 % loss bursts line up with (intro shift, path rebuild, path latency test)?

## To reproduce

The app's debug build on two phones against a SNApp with coturn, a voice call between them, and read
`remote-inbound-rtp` from WebRTC stats. Without the app: the HTTP timings above through one phone's helper
port give each leg's RTT; for UDP, an echo through a helper UDP port to a SNApp-side echo server gives the
same number without TCP.
