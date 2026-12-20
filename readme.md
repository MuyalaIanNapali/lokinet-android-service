# Lokinet 0.9.16 for Android: embedded client and helper

This tree is Lokinet **0.9.16** (upstream `stable`, commit `72902c93a`, mainnet), stripped down
to the embedded library `liblokinet` and built for Android, plus local patches. It produces:

- **`liblokinet_helper.so`**: a standalone GPLv3 program (an executable named `.so` so Android
  installs it from `jniLibs/`) that an app starts as a child process and drives over a line
  protocol on stdin/stdout. It gives the app local TCP and UDP ports that tunnel to a `.loki`
  SNApp.
- **`liblokinet.so`** and **`lokinet-probe`**: the library and a command-line test client.
- **The SNApp daemon**, built from the pristine upstream source plus the same patch, so client
  and server run the same protocol.

There is no VPN, TUN device, DNS or exit support on the client: only outbound streams and UDP
to SNApps.

## Status

- **Base:** Lokinet 0.9.16 mainnet. It talks to the public Lokinet network as it is.
- **Local patches:** about 50 findings (G1-G52) and their fixes, each tagged `android (Gnn)` in the code and
  described in `docs/plan/00-findings.md`. Among them: start and reconnect speed (G43, G44,
  G45), idle QUIC traffic (G46), idle network chatter (G47), CPU on phones (G48: crypto on the
  event loop, and per-session MACs instead of per-packet signatures between patched peers),
  suspend and clock handling (G36, G41, G51), and intro relay rotation for long streams (G52).
- **Test results:** `docs/plan/e2e-results.md`, `docs/plan/go-no-go.md`. The plan and its
  status are in `docs/plan/`, the running log in `progress.md`.

## Building

Requirements: Linux, CMake, Ninja or make, a C++17 compiler, and Android NDK
30.0.15729638 (`contrib/ndk-version`; set `ANDROID_NDK_HOME` or install it under `~/Android/Sdk/ndk`).
Dependencies (OpenSSL, unbound, expat, libsodium, libzmq, libuv) are downloaded and checked by
SHA-256 (`cmake/StaticBuild.cmake`); `contrib/fetch-deps.sh` fills an offline cache.

| What | Command | Output |
|---|---|---|
| Android, all ABIs | `JOBS=2 contrib/android.sh` (`ABIS="arm64-v8a"` to limit) | `build-android/out/<abi>/` |
| Host (Linux) | `contrib/host.sh release` (or `debug`, `asan`, `tsan`) | `build-host/<variant>/` |
| SNApp daemon | `contrib/build-daemon.sh` | `$WORK/build/daemon/lokinet` |
| Check an Android ELF | `contrib/check-elf.sh <file>` | 16 KiB alignment, bionic-only NEEDED |
| Licence bundle | `contrib/collect-licenses.sh <build-dir> <out>` | licences + `SOURCE.md` |

## Using the helper (what an app does)

Start it with:

```
liblokinet_helper.so --data-dir <dir> [--hops 1-8] [--log-level info|debug|warn|error] [--netid lokinet]
```

The default is 2 hops. Requests and events are one JSON object per line:

| Request (`op`) | What it does |
|---|---|
| `tcp` | Open (or reuse) a local TCP port that tunnels to `host:port` on a `.loki` address |
| `udp` | Open (or reuse) a local UDP relay port to `host:port` |
| `close` | Close a tunnel |
| `status` | Report readiness and tunnels |
| `network_changed` | Tell Lokinet the device's network changed (calls `lokinet_network_changed`) |

The helper sends a `hello` event (with `protocol` and `version`, currently
`0.9.16-android.1`), then `state` events (`bootstrapping`, `ready`, or `failed` if not ready
after 300 s). Each request carries an integer `id` and gets a reply with `ok` and, on failure,
`error` and `message`. Concurrent requests for the same destination share one
tunnel. Closing stdin makes it exit. The full contract (fields, errors, lifecycle) lives with
the app that uses it.

## C API

The upstream embedded API (`include/lokinet/*.h`: context, streams, UDP, address) plus these
functions, all to be called before `lokinet_context_start()` except `lokinet_network_changed`:

| Function | Purpose |
|---|---|
| `lokinet_set_data_dir(path, ctx)` | Keep the node database between runs (warm start). No identity is stored |
| `lokinet_set_path_hops(hops, ctx)` | Relays per path, 1-8 |
| `lokinet_set_router_connections(min, max, ctx)` | Number of relays to keep links with |
| `lokinet_set_keyfile(path, ctx)` | Persistent identity. Servers and tests only; clients stay ephemeral |
| `lokinet_network_changed(ctx)` | Drop links bound to the old network and rebuild; any thread |

Environment switches, for tests (defaults shown): `LOKINET_INLINE_WORK=1` (crypto on the event
loop), `LOKINET_FRAME_MAC=1` (offer session MACs), `LOKINET_INTRO_ROTATE=1` (move to another
intro relay at each rotation), `LOKINET_PUBLISH_INTROSET=0` (a client does not publish its own
introset; set to 1 for one that must be reachable by address), `LOKINET_KEEP_DEAD_PATHS=1` (keep a
timed-out path until expiry so it can reanimate), `LOKINET_SILENT_INTRO_SHIFT=1` (leave an intro
that has gone silent for 15 s). Test only: `LOKINET_TEST_ABANDON_PATH=N` (the daemon abandons its
last data path every N s).

## The server patch

The client and the SNApp daemon must come from **the same upstream base plus the same patch**.
Several changes (frame MACs, intro handling, path timing) only work, or only work well, when both
ends have them; mixing a patched client with a server from another revision is untested.

1. `contrib/make-patches.sh` diffs this tree's protocol code against a pristine upstream
   checkout (`LOKINET_UPSTREAM`, default `~/AndroidStudioProjects/lokinet-upstream-0.9.16`, at
   `72902c93a`) and writes `patches/0001-lokinet-android.patch`.
2. `contrib/build-daemon.sh` copies the pristine checkout, applies that patch, and builds the
   static daemon. Run it after every change to `llarp/`.
3. `contrib/server/run-test-server.sh [hops]` runs the test SNApp in Docker.

To apply the patch to another checkout of the same commit by hand:
`patch -p1 < patches/0001-lokinet-android.patch`.

## Testing

- `tools/e2e.sh PROBE SNAPP_ADDR`: host end-to-end checks against the test SNApp.
- `tools/phone-e2e.sh SNAPP_ADDR`: the same checks through the helper on a phone over adb.
- `tools/light-test.sh OUTDIR`: SNApp start, e2e, and an outage-recovery test, with a network
  watchdog.
- `tools/pair-test.sh PROBE`: two embedded instances talking over mainnet.
- Others (CPU, battery, sleep, WebSocket, TURN, push, UDP traces) are in `tools/`, each with a
  usage header.

## Security notes

- **Anonymity:** fewer hops lower latency at the cost of anonymity. The default is 2 relays on
  each side; the SNApp's location is protected by its own paths.
- **Client identity:** clients use a fresh, ephemeral `.loki` identity per run and, by default,
  do not publish it. Only servers should persist keys (`lokinet_set_keyfile`).
- **Frame MACs:** between two patched peers, frames inside an established session are
  authenticated with an HMAC keyed from the session key instead of an Ed25519 signature on
  every packet. Session set-up is still signed. Unpatched peers keep getting signed frames.
- **Local ports:** tunnel ports listen on `127.0.0.1` only; any app on the device can connect
  to them while they are open.
- **Licences:** see `THIRD-PARTY-LICENSES.md`. The helper is GPLv3; ship its source and notices.

## Licence

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

```
Copyright © 2018-2022 The Oxen Project
Copyright © 2018-2022 Jeff Becker
Copyright © 2018-2020 Rick V. (Historical Windows NT port and portions)
```

Third-party components: `THIRD-PARTY-LICENSES.md`.
