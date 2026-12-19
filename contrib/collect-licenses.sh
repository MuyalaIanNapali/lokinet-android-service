#!/bin/bash
# Collects the licence bundle that must ship with liblokinet_helper.so (HELPER_CONTRACT §6):
# the GPLv3 text, every bundled/statically linked component's licence, and SOURCE.md telling
# recipients where the complete corresponding source is.
#
#   contrib/collect-licenses.sh <build-dir-with-static-deps> <output-dir>
#
# <build-dir-with-static-deps> is any configured build (e.g. build-android/build-arm64-v8a); the
# downloaded dependency sources there contain their licence files.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
build=${1:?usage: collect-licenses.sh BUILD_DIR OUT_DIR}
out=${2:?usage: collect-licenses.sh BUILD_DIR OUT_DIR}
deps="$build/static-deps-sources/src"
mkdir -p "$out"

copy() {  # name source-file
    if [ -f "$2" ]; then
        cp "$2" "$out/$1"
    else
        echo "missing licence for $1: $2" >&2
        exit 1
    fi
}

copy COPYING                        "$root/LICENSE"                         # Lokinet, GPLv3
copy LICENSE.oxen-mq                "$root/external/oxen-mq/LICENSE"
copy LICENSE.oxen-encoding          "$root/external/oxen-encoding/LICENSE.txt"
copy LICENSE.oxen-logging           "$root/external/oxen-mq/oxen-logging/LICENSE"
copy LICENSE.fmt                    "$root/external/oxen-mq/oxen-logging/fmt/LICENSE"
copy LICENSE.spdlog                 "$root/external/oxen-mq/oxen-logging/spdlog/LICENSE"
copy LICENSE.cppzmq                 "$root/external/oxen-mq/cppzmq/LICENSE"
copy LICENSE.nlohmann-json          "$root/external/nlohmann/LICENSE.MIT"
copy LICENSE.uvw                    "$root/external/uvw/LICENSE"
copy LICENSE.ngtcp2                 "$root/external/ngtcp2/COPYING"
copy LICENSE.cxxopts                "$root/external/cxxopts/LICENSE"
copy LICENSE.openssl                "$deps/openssl_external/LICENSE.txt"
copy LICENSE.unbound                "$deps/unbound_external/LICENSE"
copy LICENSE.expat                  "$deps/expat_external/COPYING"
copy LICENSE.libsodium              "$deps/sodium_external/LICENSE"
copy LICENSE.libzmq                 "$deps/zmq_external/LICENSE"
copy LICENSE.libuv                  "$deps/libuv_external/LICENSE"

version=$(sed -n 's/^set(LOKINET_VERSION_TAG "\([^"]*\)".*/\1/p' "$root/CMakeLists.txt")
ndk=$(cat "$root/contrib/ndk-version")
cat > "$out/SOURCE.md" <<EOF
# liblokinet_helper: corresponding source

liblokinet_helper.so is free software under the GNU General Public License version 3 or later
(see COPYING).  It is Lokinet 0.9.16 with local changes, built as a standalone program.

Complete corresponding source:
- Base: Lokinet upstream \`stable\` branch, commit 72902c93af89b8b0eedb698318a8ec9237fa46a1
  (release 0.9.16), https://github.com/oxen-io/lokinet
- Local changes: the patch set \`0001-lokinet-android.patch\` and the stripped build tree
  (helper/, tools/, contrib/, cmake/) that this binary was built from; version tag "$version".
- Build: \`contrib/android.sh\` with Android NDK $ndk (ANDROID_API 29, c++_static).
- Static dependencies (downloaded and verified by SHA-256 at build time, see cmake/StaticBuild.cmake):
  OpenSSL, unbound, expat, libsodium, libzmq, libuv; in-tree: oxen-mq, oxen-encoding,
  oxen-logging, fmt, spdlog, cppzmq, nlohmann/json, uvw, ngtcp2, NTRU Prime (public domain).

A copy of the source is available from the distributor of this app on request, for at least
three years from the date of distribution.
EOF

cat > "$out/README.md" <<'EOF'
# Licences of liblokinet_helper.so

| Component | Licence file |
|-----------|--------------|
| Lokinet (the program) | COPYING (GPL-3.0-or-later) |
| oxen-mq, oxen-encoding, oxen-logging | LICENSE.oxen-* |
| fmt, spdlog, cppzmq, nlohmann/json, uvw, cxxopts | LICENSE.fmt, .spdlog, .cppzmq, .nlohmann-json, .uvw, .cxxopts |
| ngtcp2 | LICENSE.ngtcp2 |
| OpenSSL | LICENSE.openssl (Apache-2.0) |
| unbound | LICENSE.unbound (BSD) |
| expat | LICENSE.expat (MIT) |
| libsodium | LICENSE.libsodium (ISC) |
| libzmq | LICENSE.libzmq (MPL-2.0) |
| libuv | LICENSE.libuv (MIT) |
| NTRU Prime reference code | public domain (no licence file) |

Because Lokinet is GPLv3, the helper program as a whole is distributed under GPLv3.  See
SOURCE.md for the corresponding source.
EOF
echo "licence bundle written to $out ($(ls "$out" | wc -l) files)"
