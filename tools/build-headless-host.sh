#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
# The host (Linux) test suites of the port's code (make test). Only the PS5 app is built and
# released: no desktop emulator is built here (the PS5 build makes its own guest fixtures).
mkdir -p .local
# Thousands of dependency files and compiler checks are slow across /mnt/c.
cache_parent="${XDG_CACHE_HOME:-$HOME/.cache}"
if [[ ! -f .local/headless-cache ]] || [[ ! -d "$(cat .local/headless-cache)" ]]; then
    mkdir -p "$cache_parent"
    scratch=$(mktemp -d "$cache_parent/ps5-eden-headless.XXXXXX")
    printf '%s\n' "$root" > "$scratch/owner"
    printf '%s\n' "$scratch" > .local/headless-cache
fi
scratch=$(cat .local/headless-cache)
[[ "$scratch" == "$cache_parent"/ps5-eden-headless.* && "$(cat "$scratch/owner")" == "$root" ]]
eden="$scratch/source"
# As in prepare-build.sh: the source is Eglantine/ in this repository.
bash tools/sync-eden-source.sh "$eden"
# FFmpeg links configure probes through the compiler driver, not raw ld.
# Keep the derivative in our cache and regenerate its Makefile when it changes.
python3 - "$eden" "$scratch/build" <<'PY'
import os, pathlib, sys
jobs = os.environ.get('EDEN_BUILD_JOBS') or str(os.cpu_count())
source = pathlib.Path('Eglantine/externals/ffmpeg/CMakeLists.txt')
text = source.read_text()
for old, new in (
    ('--ld=${CMAKE_LINKER}', '--ld=${CMAKE_C_COMPILER}'),
    ('elseif (NOT (CMAKE_HOST_SYSTEM_PROCESSOR MATCHES CMAKE_SYSTEM_PROCESSOR\n    AND CMAKE_HOST_SYSTEM_NAME MATCHES CMAKE_SYSTEM_NAME))', 'elseif (CMAKE_CROSSCOMPILING)'),
    ('set(FFmpeg_MAKE_ARGS -j${SYSTEM_THREADS})', f'set(FFmpeg_MAKE_ARGS -j{jobs})'),
):
    assert text.count(old) == 1, old
    text = text.replace(old, new)
target = pathlib.Path(sys.argv[1]) / 'externals/ffmpeg/CMakeLists.txt'
if target.read_text() != text:
    target.write_text(text)
    (pathlib.Path(sys.argv[2]) / '_deps/ffmpeg-build/Makefile').unlink(missing_ok=True)
PY
cmake -S "$eden" -B "$scratch/build" -G Ninja \
    -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_LTO=OFF -DCMAKE_EXE_LINKER_FLAGS= -DEDEN_HOST_ASAN=OFF \
    -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES="$root/headless/inject.cmake" \
    -DENABLE_QT=OFF -DLICHII_CMD=OFF -DLICHII_ROOM=OFF -DLICHII_ROOM_STANDALONE=OFF \
    -DLICHII_TESTS=OFF -DBUILD_TESTING=OFF -DENABLE_OPENGL=OFF -DENABLE_CUBEB=OFF \
    -DENABLE_WEB_SERVICE=OFF -DENABLE_LIBUSB=OFF -DLICHII_CRASH_DUMPS=OFF \
    -DLICHII_USE_EXTERNAL_FFMPEG=ON -DENABLE_WERROR=OFF -Dzstd_FORCE_BUNDLED=ON \
    -DDYNARMIC_ENABLE_NO_EXECUTE_SUPPORT=ON -DDYNARMIC_IGNORE_ASSERTS=OFF \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF \
    -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_RENDER=OFF -DSDL_GPU=OFF
python3 -B "$root/headless/check_slab_lifetime.py" "$scratch/source/src/core/hle/kernel/slab_helpers.h"
cmake --build "$scratch/build" --target eden-romfs-check eden-devices-check eden-scalar-check eden-memory-check eden-ryujinx-check eden-mods-check eden-nup-check eden-shader-cache-check eden-settings-check eden-patch-library-check eden-update-check eden-update-files-check eden-profiles-check eden-save-sync-check eden-env-file-check eden-autostart-check eden-frame-gen-gate-check eden-poords4-bridge-check eden-audio-in-check eden-forwarder-tile-check eden-game-format-check eden-library-overrides-check eden-guest-clock-check -j "${EDEN_BUILD_JOBS:-$(nproc)}"
cmake --build "$scratch/build" --target eden-visibility-matrix-check eden-visibility-plan-check -j "${EDEN_BUILD_JOBS:-$(nproc)}"
cmake --build "$scratch/build" --target eden-startup-frame-trace-check eden-loading-fade-check -j "${EDEN_BUILD_JOBS:-$(nproc)}"
python3 -B "$root/tools/check-pipeline-cache.py"
python3 -B "$root/tools/check-macro-native.py"
python3 -B "$root/tools/check-heap-growth.py"
python3 -B "$root/tools/check-crash-report.py"
python3 -B "$root/tools/check-stop-limit.py"
python3 -B "$root/tools/check-image-pages.py"
python3 -B "$root/tools/check-recover-pieces.py"
python3 -B "$root/tools/check-scanner-off.py"
python3 -B "$root/tools/test_tile_filter_inspect.py"
python3 -B "$root/tools/check-refusal-fit.py"
python3 -B "$root/tools/check-fault-reclaim.py"
python3 -B "$root/tools/check-ps5-sysmix-ready.py"
python3 -B "$root/tools/check-switch2-mesh-fallback.py"
python3 -B "$root/tools/check-sheet-fetch.py"
python3 -B "$root/tools/check-igdb-facts.py"
python3 -B "$root/tools/test_igdb_fetch.py"
python3 -B "$root/tools/test_primary_user_probe_payload.py"
python3 -B "$root/tools/check-loading-texture.py"
python3 -B "$root/tools/check-loading-card.py"
python3 -B "$root/tools/check-radv-robustness.py"
"$scratch/build/bin/eden-scalar-check"
"$scratch/build/bin/eden-memory-check"
python3 -B "$root/tools/check-decoder-startup.py"
python3 -B "$root/headless/check_audio_shutdown.py" "$scratch/build/headless/core.cpp" "$scratch/source/src/core/core.cpp"
"$scratch/build/bin/eden-romfs-check"
"$scratch/build/bin/eden-ryujinx-check"
"$scratch/build/bin/eden-patch-library-check"
"$scratch/build/bin/eden-update-check"
"$scratch/build/bin/eden-update-files-check"
"$scratch/build/bin/eden-profiles-check"
"$scratch/build/bin/eden-save-sync-check"
"$scratch/build/bin/eden-env-file-check"
"$scratch/build/bin/eden-autostart-check"
"$scratch/build/bin/eden-poords4-bridge-check"
"$scratch/build/bin/eden-frame-gen-gate-check"
"$scratch/build/bin/eden-audio-in-check"
"$scratch/build/bin/eden-forwarder-tile-check"
"$scratch/build/bin/eden-game-format-check"
"$scratch/build/bin/eden-library-overrides-check"
"$scratch/build/bin/eden-guest-clock-check"
"$scratch/build/bin/eden-visibility-matrix-check"
"$scratch/build/bin/eden-startup-frame-trace-check"
"$scratch/build/bin/eden-visibility-plan-check"
"$scratch/build/bin/eden-mods-check"
"$scratch/build/bin/eden-nup-check" "$root/fixtures/nup"
"$scratch/build/bin/eden-shader-cache-check"
"$scratch/build/bin/eden-settings-check"
python3 -B "$root/tools/check-launcher-theme.py"
python3 -B "$root/tools/check-remote.py"
python3 -B "$root/tools/check-source-edit.py"
# The same against real RomM servers in Docker (only with ROMM_CHECK=1, and Docker).
python3 -B "$root/tools/check-romm.py"
bash tools/check-headless-devices.sh
# The swap store's writer thread (EDEN_SWAP_WRITER): the data write then the index write, and the
# block given back only after both. Its own check: no part of Eden is built or linked for it.
${CXX:-c++} -std=c++20 -O1 -pthread -I "$root/src" -o "$root/.local/swap-writer-check" "$root/tools/check-swap-writer.cpp"
"$root/.local/swap-writer-check"
# The descriptor table (headless/nfs/fd_paths.h): a record made from inside the table's own insert
# (the first allocation starts the heap, which opens a file) must not lock it twice (#47).
${CXX:-c++} -std=c++20 -O1 -pthread -o "$root/.local/fd-path-reentry-check" "$root/tools/check-fd-path-reentry.cpp"
"$root/.local/fd-path-reentry-check"
