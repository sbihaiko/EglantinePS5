#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the resident tile filter payload (spec #195, issue #203) with the pinned PS5 Payload
# SDK v0.42 (tools/deps.json boilerplate pin) and the pinned SQLite 3.55.0 amalgamation.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
sdk=${PS5_PAYLOAD_SDK:-"$root/../ps5-native-app-boilerplate/.deps/native/ps5-payload-sdk"}
sqlite="$root/.deps/sqlite-amalgamation-3550000"
output=${TILE_FILTER_ELF:-"$root/build/tile-filter/tile-filter.elf"}
restore_output=${TILE_FILTER_RESTORE_ELF:-"$root/build/tile-filter/tile-filter-restore.elf"}
test -x "$sdk/bin/prospero-clang" || {
    echo "Missing the pinned PS5 Payload SDK v0.42 at $sdk; run make deps" >&2
    exit 1
}
test -f "$sqlite/sqlite3.c" && test -f "$sqlite/sqlite3.h" || {
    echo "Missing the pinned SQLite 3.55.0 amalgamation at $sqlite; run make deps" >&2
    exit 1
}
pacbrew="$root/.deps/pacbrew-0.40.2/opt/ps5-payload-sdk/target/user/homebrew"
test -f "$pacbrew/lib/libcurl.a" && test -f "$pacbrew/lib/libpsl.a" || {
    echo "Missing the pinned PacBrew v0.40.2 libcurl at $pacbrew; run make deps" >&2
    exit 1
}
printf '%s  %s\n' \
    "d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a" "$sqlite/sqlite3.c" \
    "40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6" "$sqlite/sqlite3.h" \
    | sha256sum --check --strict -
grep -Eq '^#define[[:space:]]+SQLITE_VERSION[[:space:]]+"3\.55\.0"' "$sqlite/sqlite3.h" || {
    echo "SQLite header is not the pinned 3.55.0" >&2
    exit 1
}
make -s -C "$root/headless/tile_filter" \
    PS5_PAYLOAD_SDK="$sdk" \
    SQLITE_DIR="$sqlite" \
    PACBREW_DIR="$pacbrew" \
    OUTPUT="$output" \
    RESTORE_OUTPUT="$restore_output"
python3 -B "$root/tools/validate-loader-elf.py" "$output"
python3 -B "$root/tools/validate-loader-elf.py" "$restore_output"
echo "Built tile-filter ELF: $output"
echo "Built tile-filter restore ELF: $restore_output"
