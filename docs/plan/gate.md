# Gate record: Lokinet 0.9.16 on mainnet (Phase 0, task 0.7)

## 2026-11-20: PASS

**Build:** reference `stable` at `72902c93a` (0.9.16), host static build (`~/AndroidStudioProjects/lokinet-0.9-hostbuild`). Workarounds were needed (H1–H3 in `00-findings.md`): zlib mirror, autotools no-op shims, libcrypt hidden from pkg-config. The daemon `daemon/lokinet` (16 MB) and `llarp/liblokinet.so` (18 MB) were built.

**Probe:** a C program against `include/lokinet.h` (prototype of `tools/lokinet-probe.c`).

| Run | Result |
|-----|--------|
| Single client, cold | `lokinet_context_start` returned in 50 ms. Ready (`lokinet_wait_for_ready` == 0) after **100.6 s**. It loaded 4 built-in bootstrap routers. |
| ONS names `probably.loki`, `directory.loki` | "failed during endpoint ONS lookup". Probably expired names (finding G8); the app uses a raw address. |
| Serving instance, cold | Ready after **65.1 s**, address `zniiye4k…riqo.loki`. `lokinet_inbound_stream(18080)` in front of `python3 -m http.server` on `127.0.0.1:18080`. |
| Client instance, cold | Ready after **63.1 s**. Introset lookup for the server found within 0.3 s. |
| `GET /index.html` through `lokinet_outbound_stream` | The backend logged the request **about 4 s** after the stream opened. The client received `HTTP/1.0 200 OK`, 190 bytes (the whole response). EOF never arrived; the read ended at the 30 s socket timeout (finding **G1**). |
| `lokinet_close_stream` then a second stream to the same address, `GET /1m.bin` | Failed: no response; repeated "Incoming quic packet to invalid/closed client; dropping" (finding **G3**). |

**Noise during start-up:** hundreds of "no first hop candidate" and path-build timeout warnings, and some `iwp` "intro ack decrypt failed" errors (finding **G5**).

**Conclusion:** mainnet is live and usable, and embedded-to-embedded TCP over Lokinet works on the first try with defects that Phase 3 addresses. Proceed with plan v2.
