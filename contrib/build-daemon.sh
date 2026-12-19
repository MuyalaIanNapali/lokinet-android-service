#!/bin/bash
# Builds the patched Lokinet 0.9.16 *daemon* for the app's server (Phase 6.1).
#
# The daemon is built from the pristine upstream reference plus this tree's patch set, so client
# (helper) and server speak exactly the same protocol:
#   1. copy the reference checkout (LOKINET_UPSTREAM) to $WORK/src
#   2. apply the patch set written by contrib/make-patches.sh
#   3. use this tree's cmake/StaticBuild.cmake (updated, verified dependencies; offline cache;
#      archive timestamps kept, so no host autotools/yacc needed)
#   4. configure + build daemon/lokinet (static, no bootstrap tool, no liblokinet)
#
#   contrib/build-daemon.sh            -> $WORK/build/daemon/lokinet
# Environment: LOKINET_UPSTREAM (default ~/AndroidStudioProjects/lokinet-upstream-0.9.16),
#              WORK (default ~/AndroidStudioProjects/lokinet-daemon-build),
#              PATCH (default patches/0001-lokinet-android.patch)
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
up=${LOKINET_UPSTREAM:-"$HOME/AndroidStudioProjects/lokinet-upstream-0.9.16"}
work=${WORK:-"$HOME/AndroidStudioProjects/lokinet-daemon-build"}
patchfile=${PATCH:-"$root/patches/0001-lokinet-android.patch"}

"$root/contrib/make-patches.sh" >/dev/null   # make sure the patch matches this tree
mkdir -p "$work"
rsync -a --delete --exclude .git "$up/" "$work/src/"
chmod -R u+w "$work/src"
if [ -s "$patchfile" ]; then
    patch -p1 -d "$work/src" --no-backup-if-mismatch < "$patchfile"
fi
cp "$root/cmake/StaticBuild.cmake" "$work/src/cmake/StaticBuild.cmake"
# Same explicit version tag as the helper (the copy has no usable .git either).
tag=$(sed -n 's/^set(LOKINET_VERSION_TAG "\([^"]*\)".*/\1/p' "$root/CMakeLists.txt")

mirror=()
[ -d "$root/deps-cache" ] && mirror=("-DLOCAL_MIRROR=file://$root/deps-cache")

cmake -S "$work/src" -B "$work/build" -G 'Unix Makefiles' \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_STATIC_DEPS=ON -DSTATIC_LINK=ON -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_DAEMON=ON -DBUILD_LIBLOKINET=OFF -DWITH_BOOTSTRAP=OFF -DWITH_TESTS=OFF \
    -DNATIVE_BUILD=OFF -DWITH_SYSTEMD=OFF -DWITH_LTO=OFF -DBUILD_PACKAGE=OFF \
    -DFORCE_OXENMQ_SUBMODULE=ON -DFORCE_OXENC_SUBMODULE=ON -DFORCE_FMT_SUBMODULE=ON \
    -DFORCE_SPDLOG_SUBMODULE=ON -DFORCE_NLOHMANN_SUBMODULE=ON -DSUBMODULE_CHECK=OFF \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DLOKINET_VERSIONTAG="$tag" \
    "${mirror[@]}" "$@"
cmake --build "$work/build" --target lokinet -j "${JOBS:-$(nproc)}"
echo "daemon: $work/build/daemon/lokinet"
"$work/build/daemon/lokinet" --version 2>/dev/null || true
