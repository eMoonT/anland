#!/usr/bin/env bash
# shellcheck disable=SC2015
# satellite-patch-test.sh — verify the satellite raw-modifier patch is
# internally consistent and can be applied to the pinned upstream tree.
#
# This does not compile Rust (no cargo in the container); it checks:
#   * the patch file exists, is referenced by every niri sources.json, and
#     has a matching sha256 entry;
#   * the patch applies cleanly to a pristine upstream satellite checkout
#     when one is provided via SATELLITE_SRC;
#   * the normalization mapping matches anland's own xwayland.patch rule.
set -uo pipefail

HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd -- "$HERE/../../.." && pwd)
PATCH=$ROOT/producers/niri/satellite/satellite.patch
PASS=0
FAIL=0

ok() { PASS=$((PASS + 1)); printf 'ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf 'FAIL %s\n' "$1" >&2; }

[[ -f $PATCH ]] && ok 'satellite.patch exists' || { bad 'satellite.patch exists'; exit 1; }

sha=$(sha256sum "$PATCH" | cut -d' ' -f1)
for f in "$ROOT"/producers/niri/*/sources.json; do
    name=${f%/sources.json}; name=${name##*/}
    entry=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["patches"].get("satellite.patch",""))' "$f")
    [[ $entry == "$sha" ]] && ok "$name sources.json sha matches" || bad "$name sources.json sha matches"
    grep -q "$ROOT/producers/niri/satellite/satellite.patch\|\$ROOT/producers/niri/satellite/satellite.patch" "${f%sources.json}build.sh" 2>/dev/null \
        && ok "$name build.sh references shared patch" || bad "$name build.sh references shared patch"
done

# Normalization semantics: anland's xwayland.patch maps 1274 -> LINEAR.
grep -q 'modifier == 1274ULL' "$ROOT/producers/kde/Arch_v5/xwayland.patch" \
    && ok 'xwayland.patch has the 1274 -> LINEAR rule' || bad 'xwayland.patch has the 1274 -> LINEAR rule'
grep -q 'LEGACY_RAW_FD_MODIFIER: u64 = 0x4fa' "$PATCH" \
    && ok 'satellite.patch matches 0x4fa' || bad 'satellite.patch matches 0x4fa'
grep -q 'DRM_FORMAT_MOD_LINEAR: u64 = 0' "$PATCH" \
    && ok 'satellite.patch maps to LINEAR' || bad 'satellite.patch maps to LINEAR'
grep -q 'normalize_legacy_dmabuf_modifier' "$PATCH" \
    && ok 'satellite.patch wires the helper' || bad 'satellite.patch wires the helper'

if [[ -n ${SATELLITE_SRC:-} && -d ${SATELLITE_SRC}/.git ]]; then
    tmp=$(mktemp -d)
    cp -a "$SATELLITE_SRC" "$tmp/sat"
    (cd "$tmp/sat" && git checkout -q -- . && git apply --check "$PATCH") \
        && ok 'patch applies to upstream satellite' || bad 'patch applies to upstream satellite'
    rm -rf "$tmp"
else
    printf 'skip patch-apply check (set SATELLITE_SRC to an upstream checkout)\n'
fi

printf '\n%d passed, %d failed\n' "$PASS" "$FAIL"
[[ $FAIL -eq 0 ]]
