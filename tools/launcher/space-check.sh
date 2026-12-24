#!/usr/bin/env bash
# EglantinePS5 - Check the space check's arithmetic: the free space now, the free space after the
# queue, and the space that is missing for an item.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/launcher/space-check.sh

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
build=${EGLANTINEPS5_LAUNCHER_BUILD:-"$HOME/.cache/eglantineps5-launcher"}
mkdir -p "$build/space-check"
"${HOST_CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -I"$root/headless" \
    "$root/tools/launcher/space_check.cpp" \
    -o "$build/space-check/space_check"
"$build/space-check/space_check"
