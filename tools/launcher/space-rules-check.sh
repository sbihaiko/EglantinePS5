#!/usr/bin/env bash
# EglantinePS5 - Check the space check's rule before an item enters the queue.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/launcher/space-rules-check.sh

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
build=${EGLANTINEPS5_LAUNCHER_BUILD:-"$HOME/.cache/eglantineps5-launcher"}
mkdir -p "$build/space-rules-check"
"${HOST_CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -I"$root/headless/eglantineps5" \
    "$root/tools/launcher/space_rules_check.cpp" \
    -o "$build/space-rules-check/space_rules_check"
"$build/space-rules-check/space_rules_check"
