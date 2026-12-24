#!/usr/bin/env bash
# EglantinePS5 - Check the Download options panel's rules: when it opens, the row it starts on, and
# the default source it marks.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/launcher/download-options-check.sh

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
build=${EGLANTINEPS5_LAUNCHER_BUILD:-"$HOME/.cache/eglantineps5-launcher"}
mkdir -p "$build/download-options-check"
"${HOST_CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -I"$root/headless/eglantineps5" \
    "$root/tools/launcher/download_options_check.cpp" \
    -o "$build/download-options-check/download_options_check"
"$build/download-options-check/download_options_check"
