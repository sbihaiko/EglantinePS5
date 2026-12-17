#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Starts the Samba share container for the PS5 SMB catalog read (#180). Arguments go to tools/start-samba-share.py.
set -eu
exec python3 -B "$(dirname "$0")/start-samba-share.py" "$@"
