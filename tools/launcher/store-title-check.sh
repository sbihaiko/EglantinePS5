#!/usr/bin/env bash
# EglantinePS5 - Check the Store title page's rules: the default source of a download and the launch
# guard for a title that is not on the console.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/launcher/store-title-check.sh

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
build=${EGLANTINEPS5_LAUNCHER_BUILD:-"$HOME/.cache/eglantineps5-launcher"}
mkdir -p "$build/store-title-check"
"${HOST_CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -I"$root/headless/eglantineps5" \
    "$root/tools/launcher/store_title_check.cpp" \
    -o "$build/store-title-check/store_title_check"
"$build/store-title-check/store_title_check"
