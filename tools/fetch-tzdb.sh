#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Unpacks the time zone database pinned in Eglantine/cpmfile.json into a directory, then prints it.
#   fetch-tzdb.sh <directory>
# A directory that already holds zoneinfo/ is used as it is. The copy of the archive in
# Eglantine/externals/nx_tzdb/archive/ is used next, with no network. Without it, a download is
# tried five times, TZDB_RETRY_SECONDS apart (30 by default). Either archive must match the pinned
# SHA-512. The printed directory is the value of LICHII_TZDB_PATH.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
dest=$1
if [[ -d $dest/zoneinfo ]]; then
    echo "$dest"
    exit 0
fi
read -r url hash artifact < <(python3 - "$root/Eglantine/cpmfile.json" <<'PY'
import json, sys
tzdb = json.load(open(sys.argv[1]))['tzdb']
version = tzdb['version']
artifact = tzdb['artifact'].replace('%VERSION%', version)
print(f"https://{tzdb['git_host']}/{tzdb['repo']}/releases/download/{version}/{artifact}", tzdb['hash'], artifact)
PY
)
url=${TZDB_ARCHIVE_URL:-$url}
# The repository keeps a copy of the pinned archive, because git.eden-emu.dev refuses some
# GitHub-hosted runners with HTTP 403 (#230). The copy is checked against the same pinned hash.
vendored=${TZDB_VENDORED_ARCHIVE-$root/Eglantine/externals/nx_tzdb/archive/$artifact}
archive=$(mktemp)
staging=$(mktemp -d)
trap 'rm -rf "$archive" "$staging"' EXIT
for attempt in 1 2 3 4 5; do
    if [[ -f $vendored ]]; then
        cp "$vendored" "$archive"
        break
    fi
    if curl -fsSL -o "$archive" "$url"; then
        break
    fi
    if [[ $attempt == 5 ]]; then
        echo "fetch-tzdb: $url could not be downloaded after 5 attempts" >&2
        exit 1
    fi
    sleep $(( attempt * ${TZDB_RETRY_SECONDS:-30} ))
done
python3 - "$archive" "$hash" <<'PY'
import hashlib, sys
actual = hashlib.sha512(open(sys.argv[1], 'rb').read()).hexdigest()
if actual != sys.argv[2]:
    sys.exit(f'fetch-tzdb: SHA-512 {actual} does not match the pinned {sys.argv[2]}')
PY
tar -xzf "$archive" -C "$staging" --strip-components=1
rm -rf "$dest"
mkdir -p "$(dirname -- "$dest")"
mv "$staging" "$dest"
echo "$dest"
