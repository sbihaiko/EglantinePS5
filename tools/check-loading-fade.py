#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the loading fades (EDEN_LOADING_FADE, loading_fade.h; issue #224).

The offline loading harness renders the loading scene with a test card at fixed times. The test
checks the fade in from black against the spec's fade length, the one settle movement of the
featured card against the spec's offset, and that reduced motion keeps the card at rest. The
switch off keeps the old fade. It also runs the header's C++ check and pins the source: the
switch, the shader inputs, both backends' uniforms and the Vulkan glyph words that carry them.
"""
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADLESS = ROOT / "headless"
WIDTH, HEIGHT = 1920, 1080

# The spec values, written here again so the test does not read them from the code under test.
FADE_IN_OFF = 0.5
FADE_IN_ON = 0.8
SETTLE_PIXELS = 12.0
SETTLE_SECONDS = 0.35

# The card: horizontal bands, seven rows high, so a moved card shows at once.
BAND_ROWS = 7
PALETTE = [(255, 255, 255), (0, 0, 0), (255, 0, 0), (0, 255, 0), (0, 0, 255)]
# The region of the card that holds no lettering and no bar.
REGION_X = range(1500, 1800, 3)
REGION_Y = range(300, 700)
# The bar's filled part, away from its start and its end.
BAR_X = range(480, 521)
BAR_Y = range(920, 929)


def squash(text):
    return re.sub(r"\s+", " ", text)


def smoothstep(edge0, edge1, x):
    t = min(max((x - edge0) / (edge1 - edge0), 0.0), 1.0)
    return t * t * (3.0 - 2.0 * t)


def settle_spec(seconds):
    if seconds >= SETTLE_SECONDS:
        return 0.0
    return SETTLE_PIXELS * (1.0 - max(seconds, 0.0) / SETTLE_SECONDS) ** 3


def write_png(path, width, height, rows):
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff))
    raw = b"".join(b"\x00" + row for row in rows)
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                     chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def read_png(path):
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos, idat = 8, b""
    width = height = depth = color_type = interlace = None
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            width, height, depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
        elif tag == b"IDAT":
            idat += chunk
        elif tag == b"IEND":
            break
    if (depth, color_type, interlace) != (8, 6, 0):
        raise ValueError(f"{path}: expected 8-bit RGBA PNG, got depth={depth} type={color_type}")
    raw = zlib.decompress(idat)
    stride = width * 4
    rows, previous, offset = [], bytearray(stride), 0
    for _ in range(height):
        kind = raw[offset]
        offset += 1
        current = bytearray(raw[offset:offset + stride])
        offset += stride
        if kind == 1:
            for i in range(4, stride):
                current[i] = (current[i] + current[i - 4]) & 255
        elif kind == 2:
            for i in range(stride):
                current[i] = (current[i] + previous[i]) & 255
        elif kind == 3:
            for i in range(stride):
                left = current[i - 4] if i >= 4 else 0
                current[i] = (current[i] + ((left + previous[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                a = current[i - 4] if i >= 4 else 0
                b = previous[i]
                c = previous[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                current[i] = (current[i] + pred) & 255
        elif kind != 0:
            raise ValueError(f"{path}: unsupported PNG filter {kind}")
        rows.append(bytes(current))
        previous = current
    return width, height, rows


def channel(rows, x, y, c):
    return rows[y][x * 4 + c]


def band_colour(row):
    return PALETTE[(row // BAND_ROWS) % len(PALETTE)]


missing = [str(path.relative_to(ROOT)) for path in (
    HEADLESS / "loading_fade.h",
    HEADLESS / "loading_fade_check.cpp",
    HEADLESS / "loading_scene.glsl",
    HEADLESS / "graphics.cpp",
    HEADLESS / "vulkan_hud.frag",
    HEADLESS / "hud.h",
    ROOT / "tools" / "loading_harness.cpp",
    ROOT / "tools" / "loading-harness.sh",
) if not path.exists()]
if missing:
    print("RED: missing " + ", ".join(missing))
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++ or g++)")

with tempfile.TemporaryDirectory(prefix="eden-loading-fade-") as work_dir:
    work = pathlib.Path(work_dir)

    # The header: the switch read once and off by default, the fade lengths, the settle movement
    # and the fade out. Its own C++ check, built with assert() on.
    header_binary = work / "loading_fade_check"
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-I", str(HEADLESS),
         str(HEADLESS / "loading_fade_check.cpp"), "-o", str(header_binary)],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("loading_fade_check.cpp failed to compile")
    run = subprocess.run([str(header_binary)], capture_output=True, text=True, timeout=60)
    if run.returncode != 0:
        sys.stderr.write(run.stdout + run.stderr)
        sys.exit(f"loading_fade_check failed: exit {run.returncode}")

    band_texture = work / "bands.png"
    rows = []
    for y in range(HEIGHT):
        rows.append(bytes(band_colour(y) + (255,)) * WIDTH)
    write_png(band_texture, WIDTH, HEIGHT, rows)

    def render(name, seconds, *extra):
        out = work / f"{name}.png"
        command = ["bash", "tools/loading-harness.sh", "--state", "2,450,0,0,0",
                   "--seconds", f"{seconds}", *extra, "--out", str(out)]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300)
        if result.returncode != 0:
            sys.stderr.write(result.stdout + result.stderr)
            sys.exit(f"loading harness failed: {' '.join(command)}")
        width, height, pixels = read_png(out)
        if (width, height) != (WIDTH, HEIGHT):
            sys.exit(f"render {name} is not 1920x1080")
        return pixels

    # AC 1: the loading screen fades in from black over the switch's fade length. The bar is
    # filled and lit, so its brightness shows the fade as a ratio between the two renders.
    off = render("bar_off", 0.3)
    on = render("bar_on", 0.3, "--fade")
    off_level = sum(channel(off, x, y, c) for x in BAR_X for y in BAR_Y for c in range(3))
    on_level = sum(channel(on, x, y, c) for x in BAR_X for y in BAR_Y for c in range(3))
    expected = smoothstep(0, FADE_IN_ON, 0.3) / smoothstep(0, FADE_IN_OFF, 0.3)
    if off_level == 0 or abs(on_level / off_level - expected) > 0.03 * expected:
        sys.exit(f"fade in does not follow the spec length: ratio {on_level / off_level:.3f}, "
                 f"expected {expected:.3f}")

    # The card at rest: the band texture times the fade, within three levels.
    def rest_error(render_rows, fade, shift=0):
        total, count = 0, 0
        for y in REGION_Y:
            for x in REGION_X:
                for c in range(3):
                    want = band_colour(y)[c] * fade
                    total += abs(channel(render_rows, x, y + shift, c) - want)
                    count += 1
        return total / count

    card_off = render("card_off", 0.2, "--texture", str(band_texture))
    card_on = render("card_on", 0.2, "--texture", str(band_texture), "--fade")
    card_calm = render("card_calm", 0.2, "--texture", str(band_texture), "--fade", "--calm")

    # AC 6: the switch off keeps the old fade over half a second.
    off_fade = smoothstep(0, FADE_IN_OFF, 0.2)
    if rest_error(card_off, off_fade) > 3:
        sys.exit("the switch off does not keep the old fade over the card")

    # AC 4: reduced motion keeps the card at rest.
    on_fade = smoothstep(0, FADE_IN_ON, 0.2)
    calm_error = rest_error(card_calm, on_fade)
    if calm_error > 3:
        sys.exit(f"reduced motion moved the card: mean error {calm_error:.2f} levels")

    # AC 2: with the switch on the card makes one settle movement, away from rest.
    # Compare the switch-on card with the card at rest (same fade and time) at each row shift.
    shift_spec = settle_spec(0.2)
    errors = {}
    for shift in range(-8, 9):
        total, count = 0, 0
        for y in REGION_Y:
            for x in REGION_X:
                for c in range(3):
                    total += abs(channel(card_on, x, y, c) - channel(card_calm, x, y + shift, c))
                    count += 1
        errors[shift] = total / count
    best_shift = min(errors, key=errors.get)
    if abs(abs(best_shift) - shift_spec) > 1.0:
        sys.exit(f"settle movement is not the spec offset: best shift {best_shift} rows, "
                 f"expected about {shift_spec:.2f}")
    if errors[best_shift] * 2 > errors[0]:
        sys.exit(f"the switch on did not move the card: error {errors[0]:.2f} unshifted, "
                 f"{errors[best_shift]:.2f} at shift {best_shift}")

    # Source checks: the switch, the shader inputs and both backends' uniforms.
    scene_code = squash((HEADLESS / "loading_scene.glsl").read_text())
    for needed in (
        "float fade_in, float settle",
        "smoothstep(0.0, fade_in, seconds)",
        "if (has_backdrop) color = texture(backdrop, vec2(uv.x, 1.0 - uv.y + settle / size.y)).rgb;",
    ):
        if needed not in scene_code:
            sys.exit(f"headless/loading_scene.glsl is missing: {needed}")

    graphics_code = squash((HEADLESS / "graphics.cpp").read_text())
    for needed in (
        '#include "loading_fade.h"',
        'glGetUniformLocation(loading_program, "fade_in")',
        'glGetUniformLocation(loading_program, "settle")',
        "loading_scene(gl_FragCoord.xy, size, seconds, state, backdrop, has_backdrop != 0, fade_in, settle)",
    ):
        if needed not in graphics_code:
            sys.exit(f"headless/graphics.cpp is missing: {needed}")

    frag_code = squash((HEADLESS / "vulkan_hud.frag").read_text())
    for needed in (
        "uintBitsToFloat(glyphs[25])",
        "uintBitsToFloat(glyphs[26])",
        "float(text.loading - 1u) * 0.001, state, backdrop, glyphs[24] != 0u, fade_in, settle)",
    ):
        if needed not in frag_code:
            sys.exit(f"headless/vulkan_hud.frag is missing: {needed}")

    hud_code = squash((HEADLESS / "hud.h").read_text())
    for needed in ("snapshot.glyphs[25] =", "snapshot.glyphs[26] ="):
        if needed not in hud_code:
            sys.exit(f"headless/hud.h does not set the Vulkan loading word: {needed}")

    # The switch: read once at start and listed with the other read-once switches and the README.
    if "EDEN_LOADING_FADE" not in (HEADLESS / "game_env_file.h").read_text():
        sys.exit("headless/game_env_file.h does not list EDEN_LOADING_FADE as read once at start")
    if "EDEN_LOADING_FADE" not in (ROOT / "README.md").read_text():
        sys.exit("README.md does not document EDEN_LOADING_FADE")

    # The Vulkan HUD shader includes the scene and must still compile to valid SPIR-V.
    glslang = shutil.which("glslangValidator")
    if glslang is None:
        sys.exit("glslangValidator is needed for the Vulkan HUD shader check")
    spirv = work / "vulkan_hud.frag.spv"
    compiled = subprocess.run(
        [glslang, "-V", "--target-env", "vulkan1.0", "-o", str(spirv), str(HEADLESS / "vulkan_hud.frag")],
        cwd=ROOT, capture_output=True, text=True, timeout=120)
    if compiled.returncode != 0:
        sys.stderr.write(compiled.stdout + compiled.stderr)
        sys.exit("headless/vulkan_hud.frag does not compile to Vulkan SPIR-V")

print("loading fade tests PASS")
