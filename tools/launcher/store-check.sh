#!/usr/bin/env bash
# EglantinePS5 - Check the Store's titles: the merge of the download sources' games, their labels,
# and the search and filters of the grid.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/launcher/store-check.sh

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
build=${EGLANTINEPS5_LAUNCHER_BUILD:-"$HOME/.cache/eglantineps5-launcher"}
mkdir -p "$build/store-check"
"${HOST_CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -I"$root/headless/eglantineps5" \
    "$root/tools/launcher/store_check.cpp" "$root/headless/eglantineps5/pe/ui/store_titles.cpp" \
    "$root/headless/eglantineps5/pe/ui/store_filter.cpp" \
    -o "$build/store-check/store_check"
"$build/store-check/store_check"
