#!/bin/bash
# Generates the patch set that turns pristine upstream lokinet (the reference clone) into the
# protocol code used by this tree, so the server daemon can be built with the same changes.
#
#   LOKINET_UPSTREAM  pristine upstream clone (default ~/AndroidStudioProjects/lokinet-upstream-0.9.16)
#   OUT               output directory (default patches/)
#
# Compared: llarp/, include/, crypto/ and the protocol-relevant submodules (oxen-mq, oxen-encoding,
# uvw, ngtcp2).  Files present upstream but missing here (removed by the Android strip) are NOT
# emitted as deletions; the daemon still needs them.  CMakeLists.txt / *.cmake files are excluded:
# build changes the daemon needs live in contrib/upstream-cmake.patch.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
up=${LOKINET_UPSTREAM:-"$HOME/AndroidStudioProjects/lokinet-upstream-0.9.16"}
out=${OUT:-"$root/patches"}

[ -d "$up/llarp" ] || { echo "no upstream clone at $up" >&2; exit 1; }
mkdir -p "$out"

patch="$out/0001-lokinet-android.patch"
series="$out/SERIES"
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT

cd "$root"
files=()
while IFS= read -r f; do
    case "$f" in */CMakeLists.txt|CMakeLists.txt|*.cmake) continue ;; esac
    if [ -f "$up/$f" ]; then
        if ! cmp -s "$up/$f" "$f"; then
            diff -u --label "a/$f" --label "b/$f" "$up/$f" "$f" >> "$tmp" || true
            files+=("M $f")
        fi
    else
        diff -u --label "/dev/null" --label "b/$f" /dev/null "$f" >> "$tmp" || true
        files+=("A $f")
    fi
done < <(find llarp include crypto external/oxen-mq external/oxen-encoding external/uvw external/ngtcp2 -type f 2>/dev/null | LC_ALL=C sort)

if [ ${#files[@]} -eq 0 ]; then
    : > "$patch"
    { echo "# base: $(git -C "$up" rev-parse HEAD 2>/dev/null || echo unknown)"; echo "# no differences"; } > "$series"
    echo "no differences"
    exit 0
fi

mv "$tmp" "$patch"
trap - EXIT
{
    echo "# base: $(git -C "$up" rev-parse HEAD 2>/dev/null || echo unknown)"
    echo "# generated: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# sha256: $(sha256sum "$patch" | cut -d' ' -f1)"
    printf '%s\n' "${files[@]}"
} > "$series"
echo "${#files[@]} file(s) differ; wrote $patch"
