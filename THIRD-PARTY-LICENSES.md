# Third-party components and licences

`liblokinet_helper.so` (and the `liblokinet` library it is built from) is one program that
statically links everything below. The SNApp daemon built from the same tree links the same set.
`contrib/collect-licenses.sh <build-dir> <out-dir>` copies every licence text listed here, plus
a `SOURCE.md` naming the corresponding source, into the bundle that must ship with the binary.

## What this means for an app that ships the helper

- **The helper is GPLv3.** Lokinet is GPLv3, so the combined helper binary is GPLv3, whatever the
  licences of the parts it links.
- **Anyone who receives the helper must be able to get its complete corresponding source** (this
  tree plus the upstream base commit and the patch in `patches/`), and must get the GPLv3 text
  and the licence notices below with it.
- **The app itself is not made GPLv3 by shipping the helper**, as long as the helper stays a
  separate program: it runs as its own process, and the app talks to it only over the line
  protocol on stdin/stdout (`helper/`, the helper contract). Linking `liblokinet` directly into
  the app's own process (JNI, `System.loadLibrary`) would make the app a combined work under
  GPLv3. That is why the app uses the helper and not the library.
- This is a summary for engineers, not legal advice.

## Components

| Component | Version | Licence | Where | Licence file |
|---|---|---|---|---|
| Lokinet (llarp, helper) | 0.9.16 (`72902c93a`) + local patches | GPL-3.0-or-later | this tree | `LICENSE` |
| oxen-mq | in tree | BSD-3-Clause | `external/oxen-mq` | `external/oxen-mq/LICENSE` |
| oxen-encoding | in tree | LGPL-3.0 (per its `LICENSE.txt`) | `external/oxen-encoding` | `external/oxen-encoding/LICENSE.txt` |
| oxen-logging | in tree | BSD-3-Clause | `external/oxen-mq/oxen-logging` | `…/oxen-logging/LICENSE` |
| fmt | in tree | MIT | `…/oxen-logging/fmt` | `…/fmt/LICENSE` |
| spdlog | in tree | MIT | `…/oxen-logging/spdlog` | `…/spdlog/LICENSE` |
| cppzmq | in tree | MIT | `external/oxen-mq/cppzmq` | `…/cppzmq/LICENSE` |
| ngtcp2 | in tree | MIT | `external/ngtcp2` | `external/ngtcp2/COPYING` |
| nlohmann/json | in tree | MIT | `external/nlohmann` | `external/nlohmann/LICENSE.MIT` |
| uvw | in tree | MIT | `external/uvw` | `external/uvw/LICENSE` |
| cxxopts | in tree | MIT | `external/cxxopts` | `external/cxxopts/LICENSE` |
| NTRU Prime (libntrup) | 20171206 reference code | Public domain (reference implementation; no licence file in tree) | `crypto/libntrup` | none |
| libuv | 1.44.2 | MIT (docs CC BY 4.0, not shipped) | downloaded at build | `LICENSE` |
| libsodium | 1.0.22 | ISC | downloaded at build | `LICENSE` |
| libzmq | 4.3.5 | MPL-2.0 | downloaded at build | `LICENSE` |
| unbound | 1.26.2 | BSD-3-Clause | downloaded at build | `LICENSE` |
| expat | 2.10.0 | MIT | downloaded at build | `COPYING` |
| OpenSSL | 3.5.9 | Apache-2.0 | downloaded at build | `LICENSE.txt` |
| LLVM libc++ (NDK `c++_static`) | NDK 30.0.15729638 | Apache-2.0 WITH LLVM-exception | Android NDK | not required for binaries (LLVM exception) |

Downloaded dependencies are fetched and checked by SHA-256 in `cmake/StaticBuild.cmake`.

Not linked, so not listed above: `external/cpr` (only built for tools that are not part of this
build; needs libcurl), zlib (the Android helper links only `libc`, `libm`, `libdl` and `liblog`
from the system).

## Notes on specific licences

- **MPL-2.0 (libzmq):** file-level copyleft. Unmodified, static linking is fine; the licence
  text must ship, and the libzmq source must be available (the build downloads the official
  release tarball, named in `SOURCE.md`).
- **Apache-2.0 (OpenSSL 3):** compatible with GPLv3. Ship the licence text.
- **LGPL-3.0 (oxen-encoding):** compatible with GPLv3; it is header-only code in a GPLv3
  program, whose full source is available anyway.
