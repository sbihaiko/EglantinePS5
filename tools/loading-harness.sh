#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Offline render harness of the loading scene (#218): renders headless/loading_scene.glsl at
# 1920x1080 for a given state and optional card texture, and writes a PNG. Runs on the host with
# no console. Usage:
#   tools/loading-harness.sh [--state STEP,PROGRESS,BUILT,TOTAL,ELAPSED] [--seconds S]
#                            [--texture CARD.png] --out RENDER.png
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cxx=${HOST_CXX:-${CXX:-c++}}
build=${EDEN_LOADING_HARNESS_BUILD:-"$root/.scratch/loading-harness"}
bin="$build/loading-harness"
source_file="$root/tools/loading_harness.cpp"
stb_write="$root/tools/launcher/stb/stb_image_write.h"
stb_image="$root/Eglantine/externals/stb/stb_image.h"
card_header="$root/headless/loading_card.h"

if [[ ! -x $bin || $source_file -nt $bin || $stb_write -nt $bin || $stb_image -nt $bin || $card_header -nt $bin ]]; then
    mkdir -p "$build"
    flags=(-std=c++20 -O2 -Wall -Wextra -Wno-deprecated-declarations
           -I "$root/tools/launcher/stb" -I "$root/Eglantine/externals/stb" -I "$root/headless")
    if [[ $(uname -s) == Darwin ]]; then
        "$cxx" "${flags[@]}" "$source_file" -o "$bin.tmp" -framework OpenGL
    else
        "$cxx" "${flags[@]}" "$source_file" -o "$bin.tmp" -lEGL -lGL -lm
    fi
    mv "$bin.tmp" "$bin"
fi

if [[ $(uname -s) == Darwin ]]; then
    exec "$bin" --shaders "$root/headless" "$@"
else
    # Mesa's surfaceless platform with its software renderer: no display or GPU is needed.
    exec env EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe \
        "$bin" --shaders "$root/headless" "$@"
fi
