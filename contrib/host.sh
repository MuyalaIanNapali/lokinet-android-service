#!/bin/bash
# Native (Linux) build of the embedded liblokinet (0.9.16) and the test tools.
#
#   contrib/host.sh [release|debug|asan|tsan] [extra cmake args...]
#
# Build directory: build-host/<variant>.  Library: build-host/<variant>/llarp/liblokinet.so;
# tools: build-host/<variant>/tools/.
set -euo pipefail

variant=${1:-release}
shift || true

root=$(cd "$(dirname "$0")/.." && pwd)
build="$root/build-host/$variant"

case "$variant" in
    release) args=(-DCMAKE_BUILD_TYPE=Release) ;;
    debug)   args=(-DCMAKE_BUILD_TYPE=Debug) ;;
    asan)    args=(-DCMAKE_BUILD_TYPE=Debug "-DXSAN=address,undefined") ;;
    tsan)    args=(-DCMAKE_BUILD_TYPE=Debug -DXSAN=thread) ;;
    *) echo "unknown variant '$variant' (release|debug|asan|tsan)" >&2; exit 64 ;;
esac

# libcrypt is off: the host libcrypt.a is not PIC (finding H3).

mirror=()
[ -d "$root/deps-cache" ] && mirror=("-DLOCAL_MIRROR=file://$root/deps-cache")

cmake -S "$root" -B "$build" -G 'Unix Makefiles' \
    "${args[@]}" \
    -DBUILD_STATIC_DEPS=ON \
    -DSTATIC_LINK=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_LIBLOKINET=ON \
    -DBUILD_DAEMON=OFF \
    -DWITH_TESTS=OFF \
    -DWITH_BOOTSTRAP=OFF \
    -DNATIVE_BUILD=OFF \
    -DWITH_SYSTEMD=OFF \
    -DFORCE_OXENMQ_SUBMODULE=ON \
    -DFORCE_OXENC_SUBMODULE=ON \
    -DFORCE_FMT_SUBMODULE=ON \
    -DFORCE_SPDLOG_SUBMODULE=ON \
    -DFORCE_NLOHMANN_SUBMODULE=ON \
    -DSUBMODULE_CHECK=OFF \
    -DWITH_LTO=OFF \
    -DLOKINET_BUILD_TOOLS=ON \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DWITH_LIBCRYPT=OFF \
    -DWARNINGS_AS_ERRORS=ON \
    "${mirror[@]}" \
    "$@"

cmake --build "$build" -j "${JOBS:-$(nproc)}"
