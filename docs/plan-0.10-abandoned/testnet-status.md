# Testnet status (Phase 0, task 0.7)

## 2026-11-20, 20:22 UTC+3: gate FAILED, the testnet bootstrap relay does not answer

**Bootstrap contact** (`contrib/bootstrap/testnet.signed`, compiled into the library):

| Field | Value |
|-------|-------|
| Relay ID | `55fxrybf3jtausbnmxpgwcsz9t8qkf5pr8t5f4xyto4omjrkorp` |
| Address | `23.88.6.250`, UDP port `10720` |
| Signed | 2025-06-30 01:17:49 UTC (`t` field) |
| Format | 0.10 (`v` = `000a00`) |

**Checks**

1. ICMP: `ping 23.88.6.250` replies, RTT about 180 ms. The host is up.
2. `lokinet-probe --network testnet --timeout 180 connect` (host debug build):
   - The client starts normally (`Client started @ a8ux…loki`) and loads the fallback RC (`Loaded 1 testnet default fallback bootstrap router contact(s)`).
   - It sends a QUIC handshake to the relay. **No answer**: every attempt ends with `passed idle expiry timer` after 10 s, then `Bootstrap fetch failed: timeout`.
   - It retries with growing back-off (3, 6, 9, 12, 15 s …) for 180 s, with 0 RCs and 0 connections throughout.
   - Exit code 2 (timeout).
3. Newer bootstrap data upstream:
   - `origin/dev` head is `50054886`, the same commit as our baseline. Our `testnet.signed` is the latest on `dev` (last changed in `f8eba8db6 "Update testnet bootstrap fallback"`).
   - `dev-next` (last commit 2023-08-11) and the packaging branches (`debian/forky`, `ubuntu/noble`, …) carry an older `testnet.signed` (sha256 `573cf103…`) from the 0.9 era. It is not usable by 0.10.
   - The packaging branches show that upstream released **0.9.16** (Debian forky package dated 2026-10-13), so the 0.9 line is still maintained and newer than the 0.9.14 assumed in the plan.

**Outcome**, using the table in `01-phase0-baseline-and-test-tools.md` task 0.7: "No answer from the bootstrap relay". The testnet is down or has moved, and there is no newer 0.10 bootstrap contact anywhere upstream.

**Consequence:** everything in later phases that needs a live network (probe `connect`/`udp-echo`/`tcp-echo`, Phase 4 device checks, all of Phase 6) cannot be verified. Offline work can continue: the build (Phase 1), compiler clean-up (Phase 2), the TCP splice code via `tunnel-loopback-test` (Phase 3), and JNI (Phase 5).

**Decision needed.** Options listed in the plan's README, section 6:
1. Wait for upstream, or ask the Oxen developers whether the 0.10 testnet still runs and where.
2. Find or run another 0.10 relay. A 0.10 relay normally needs an oxend service node, so a private test network may be possible with the daemon's `[lokid] disable-testing` and a hand-made bootstrap RC; that would be a separate investigation.
3. Switch the whole effort to the maintained 0.9 line (0.9.16) on the live mainnet. This has a different API (the C API in `lokinet.h`: streams and UDP), and the stripped tree here would have to be redone from that tag.
