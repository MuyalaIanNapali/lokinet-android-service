#!/bin/bash
# Checks an Android ELF (shared library or PIE executable) built by this tree:
#   - every LOAD segment aligned to >= 16 KiB (required on 16 KiB-page devices, Android 15+)
#   - NEEDED only lists bionic system libraries
#   - optionally: required exported symbols are present (--require-symbol NAME, repeatable)
#
#   contrib/check-elf.sh [--require-symbol NAME]... FILE...
# Uses llvm-readelf/llvm-nm from $NDK (or the newest NDK under ~/Android/Sdk/ndk), else PATH.
set -uo pipefail

syms=()
files=()
while [ $# -gt 0 ]; do
    case "$1" in
        --require-symbol) syms+=("$2"); shift 2 ;;
        *) files+=("$1"); shift ;;
    esac
done
[ ${#files[@]} -gt 0 ] || { echo "usage: check-elf.sh [--require-symbol NAME]... FILE..." >&2; exit 64; }

ndk=${NDK:-$(ls -d "$HOME"/Android/Sdk/ndk/*/ 2>/dev/null | sort -V | tail -n1)}
bin=$(ls -d "${ndk%/}"/toolchains/llvm/prebuilt/*/bin 2>/dev/null | head -n1)
readelf=${bin:+$bin/}llvm-readelf
nm=${bin:+$bin/}llvm-nm
command -v "$readelf" >/dev/null || readelf=readelf
command -v "$nm" >/dev/null || nm=nm

allowed=${ALLOWED_NEEDED:-'^(libc|libm|libdl|liblog)\.so$'}
fail=0
for f in "${files[@]}"; do
    ok=1
    # 1. alignment of LOAD segments (last column of the program header table)
    while read -r align; do
        if (( align < 0x4000 )); then
            echo "FAIL $f: LOAD segment alignment $(printf '0x%x' "$align") < 0x4000"
            ok=0
        fi
    done < <("$readelf" -lW "$f" | awk '$1=="LOAD"{print $NF}')
    # 2. NEEDED entries
    while read -r lib; do
        [[ $lib =~ $allowed ]] || { echo "FAIL $f: unexpected NEEDED $lib"; ok=0; }
    done < <("$readelf" -dW "$f" | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p')
    # 3. required symbols
    if [ ${#syms[@]} -gt 0 ]; then
        exported=$("$nm" -D --defined-only "$f" 2>/dev/null | awk '{print $NF}')
        for s in "${syms[@]}"; do
            grep -qx -- "$s" <<<"$exported" || { echo "FAIL $f: missing exported symbol $s"; ok=0; }
        done
    fi
    type=$("$readelf" -hW "$f" | awk -F: '/Type:/{gsub(/^ +/,"",$2); print $2}')
    if (( ok )); then
        echo "OK   $f ($type, $(du -h "$f" | cut -f1))"
    else
        fail=1
    fi
done
exit $fail
