#!/bin/bash
# Fills deps-cache/ with every dependency tarball named in cmake/StaticBuild.cmake, verified against
# the *_HASH values there.  contrib/android-configure.sh and contrib/host.sh pass
# -DLOCAL_MIRROR=file://<tree>/deps-cache when the directory exists, so later builds need no network
# and a dead upstream mirror can no longer break a build (Phase 1 task 1.3).
#
#   contrib/fetch-deps.sh          download what is missing, verify everything
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cache="$root/deps-cache"
mkdir -p "$cache"

# Print "SOURCE<TAB>HASHALGO<TAB>HASH<TAB>URL1 URL2..." for each dependency, resolving ${VAR}s.
python3 -I - "$root/cmake/StaticBuild.cmake" > "$cache/.list" <<'EOF'
import re, sys
text = open(sys.argv[1]).read()
vars = {"LOCAL_MIRROR": ""}
# collect simple set(NAME value...) and string(REPLACE "." "_" OUT "R_${V}") definitions in order
for m in re.finditer(r'^(set|string)\((.*?)\)\s*$', text, re.M | re.S):
    kind, body = m.group(1), m.group(2)
    if kind == "string":
        r = re.match(r'REPLACE\s+"\."\s+"_"\s+(\w+)\s+"([^"]*)"', body)
        if r:
            vars[r.group(1)] = r.group(2)  # resolved below together with the rest
        continue
    toks = body.split()
    if not toks:
        continue
    name, vals = toks[0], [t for t in toks[1:]]
    if "CACHE" in vals:
        vals = vals[: vals.index("CACHE")]
    vars[name] = " ".join(vals)

def expand(v, depth=0):
    for _ in range(10):
        nv = re.sub(r'\$\{(\w+)\}', lambda m: vars.get(m.group(1), ""), v)
        if nv == v:
            break
        v = nv
    return v

# EXPAT_TAG is "R_${EXPAT_VERSION}" with dots replaced by underscores
if "EXPAT_TAG" in vars:
    vars["EXPAT_TAG"] = expand(vars["EXPAT_TAG"]).replace(".", "_")

for name in sorted(k[:-7] for k in vars if k.endswith("_SOURCE")):
    src = expand(vars[name + "_SOURCE"])
    h = expand(vars.get(name + "_HASH", ""))
    mirrors = expand(vars.get(name + "_MIRROR", "")).split()
    if not src or "=" not in h:
        continue
    algo, digest = h.split("=", 1)
    print("\t".join([src, algo, digest, " ".join(m.rstrip("/") + "/" + src for m in mirrors)]))
EOF

fail=0
while IFS=$'\t' read -r src algo digest urls; do
    f="$cache/$src"
    case "$algo" in
        SHA256) sum=sha256sum ;;
        SHA512) sum=sha512sum ;;
        SHA3_256) sum="openssl dgst -sha3-256 -r" ;;
        *) echo "unsupported hash $algo for $src" >&2; fail=1; continue ;;
    esac
    if [ ! -f "$f" ]; then
        for u in $urls; do
            echo "fetch $u"
            if curl -sSfL --max-time 600 -o "$f.part" "$u"; then
                mv "$f.part" "$f"
                break
            fi
            rm -f "$f.part"
        done
    fi
    if [ ! -f "$f" ]; then
        echo "FAIL $src: no mirror worked"
        fail=1
        continue
    fi
    got=$($sum "$f" | cut -d' ' -f1)
    if [ "$got" = "$digest" ]; then
        echo "OK   $src"
    else
        echo "FAIL $src: $algo mismatch (got $got)"
        mv "$f" "$f.bad"
        fail=1
    fi
done < "$cache/.list"
rm -f "$cache/.list"
exit $fail
