#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the loading scene's per-game backdrop texture and its offline render harness (#218).

The offline harness renders the real loading_scene shader at 1920x1080 on the host, with no
console. The test compares its no-texture render with the reference capture made before the
texture path existed, then renders a four-colour test texture and checks that the texture fills
the screen, keeps its orientation, and sits behind the progress bar. The source checks pin the
EDEN_LOADING_TEXTURE switch (read once at start, default off), both backends' texture bindings and
the Vulkan shader's compilation.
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
REFERENCE = ROOT / "tools" / "loading_reference" / "no_texture.png"
WIDTH, HEIGHT = 1920, 1080


def squash(text):
    return re.sub(r"\s+", " ", text)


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


def rgb(rows, x, y):
    offset = x * 4
    return tuple(rows[y][offset:offset + 3])


missing = [str(path.relative_to(ROOT)) for path in (
    HEADLESS / "loading_texture.h",
    ROOT / "tools" / "loading_harness.cpp",
    ROOT / "tools" / "loading-harness.sh",
    REFERENCE,
) if not path.exists()]
if missing:
    print("RED: missing " + ", ".join(missing))
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")

with tempfile.TemporaryDirectory(prefix="eden-loading-texture-") as work_dir:
    work = pathlib.Path(work_dir)

    # The switch and the shared card holder: default off, truthy spellings, read once at start,
    # one serial per new 1920x1080 card.
    header_test = work / "header_check.cpp"
    header_binary = work / "header_check"
    header_test.write_text(r'''
#include "game_env_file.h"
#include "loading_texture.h"
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
    using namespace Eden::LoadingTexture;
    const bool expect_on = argc > 1 && std::string_view(argv[1]) == "on";
    if (Enabled() != expect_on) {
        std::puts("Enabled did not match the environment");
        return 1;
    }
    if (Requested(nullptr) || Requested("") || Requested("0")) {
        std::puts("an unset, empty or zero value turned the switch on");
        return 2;
    }
    if (!Requested("1") || !Requested("true") || !Requested("yes") || !Requested("on")) {
        std::puts("a truthy value did not turn the switch on");
        return 3;
    }
    if (!Eden::GameEnv::ReadOnceAtStart(kSwitch)) {
        std::puts("the switch is not read once at app start");
        return 4;
    }
    if (kWidth != 1920 || kHeight != 1080 || kPixelBytes != 1920ull * 1080ull * 4ull) {
        std::puts("the card size is not 1920x1080 RGBA8");
        return 5;
    }
    if (Current()) {
        std::puts("a card was present before any was set");
        return 6;
    }
    std::vector<std::uint8_t> pixels(kPixelBytes, 0x5a);
    const std::uint64_t first = Set(std::move(pixels));
    if (!first || !Current() || Current()->serial != first ||
        Current()->rgba.size() != kPixelBytes || Current()->rgba[123] != 0x5a) {
        std::puts("the set card is not readable");
        return 7;
    }
    std::vector<std::uint8_t> other(kPixelBytes, 0x33);
    const std::uint64_t second = Set(std::move(other));
    if (!second || second <= first || !Current() || Current()->serial != second ||
        Current()->rgba[0] != 0x33) {
        std::puts("a second card did not get its own serial");
        return 8;
    }
    if (Set(std::vector<std::uint8_t>(16, 0)) != 0 || !Current() ||
        Current()->serial != second) {
        std::puts("a card of the wrong size was accepted");
        return 9;
    }
    if (Clear() != 0 || Current()) {
        std::puts("clear did not remove the card");
        return 10;
    }
    std::puts("loading texture header PASS");
    return 0;
}
''')
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(HEADLESS),
         str(header_test), "-o", str(header_binary)],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("loading texture header check failed to compile")
    base_env = {k: v for k, v in os.environ.items() if k != "EDEN_LOADING_TEXTURE"}
    for value, expect in ((None, "off"), ("0", "off"), ("1", "on"), ("true", "on")):
        env = dict(base_env)
        if value is not None:
            env["EDEN_LOADING_TEXTURE"] = value
        run = subprocess.run([str(header_binary), expect], capture_output=True, text=True,
                             timeout=60, env=env)
        if run.returncode != 0 or "loading texture header PASS" not in run.stdout:
            sys.stderr.write(run.stdout + run.stderr)
            sys.exit(f"loading texture header check failed for {value!r}: exit {run.returncode}")

    # The test texture: four solid quadrants, distinct enough to show orientation and fill.
    quadrants = {(True, True): (230, 40, 60), (True, False): (40, 200, 80),
                 (False, True): (40, 80, 220), (False, False): (220, 200, 40)}
    texture = work / "texture.png"
    rows = []
    for y in range(HEIGHT):
        top = y < HEIGHT // 2
        left = bytes(quadrants[(top, True)] + (255,))
        right = bytes(quadrants[(top, False)] + (255,))
        rows.append(left * (WIDTH // 2) + right * (WIDTH // 2))
    write_png(texture, WIDTH, HEIGHT, rows)

    def harness(out, *extra):
        command = ["bash", "tools/loading-harness.sh", "--state", "2,450,0,0,0",
                   "--seconds", "6", "--out", str(out), *extra]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=180)
        if result.returncode != 0:
            sys.stderr.write(result.stdout + result.stderr)
            sys.exit(f"loading harness failed: {' '.join(command)}")
        return out

    plain_path = harness(work / "plain.png")
    textured_path = harness(work / "textured.png", "--texture", str(texture))
    if not plain_path.read_bytes() or not textured_path.read_bytes():
        sys.exit("the harness did not write its PNG files")

    plain_w, plain_h, plain = read_png(plain_path)
    textured_w, textured_h, textured = read_png(textured_path)
    ref_w, ref_h, reference = read_png(REFERENCE)
    if (plain_w, plain_h) != (WIDTH, HEIGHT) or (textured_w, textured_h) != (WIDTH, HEIGHT) or \
            (ref_w, ref_h) != (WIDTH, HEIGHT):
        sys.exit("a render is not 1920x1080")

    # AC: with no texture the loading screen looks the same as before the texture path.
    worst, total, count = 0, 0, WIDTH * HEIGHT * 3
    for y in range(HEIGHT):
        a, b = reference[y], plain[y]
        if a == b:
            continue
        for offset in range(0, WIDTH * 4, 4):
            for channel in range(3):
                d = abs(a[offset + channel] - b[offset + channel])
                total += d
                if d > worst:
                    worst = d
    mean = total / count
    if worst > 6 or mean > 1.5:
        sys.exit(f"no-texture render changed: max channel diff {worst}, mean {mean:.3f}")

    # AC: with a test texture the texture fills the screen, in the right orientation.
    corner_points = [(30, 30, (230, 40, 60)), (1890, 30, (40, 200, 80)),
                     (30, 1050, (40, 80, 220)), (1890, 1050, (220, 200, 40)),
                     (500, 60, (230, 40, 60)), (1600, 300, (40, 200, 80)),
                     (200, 1040, (40, 80, 220)), (1400, 800, (220, 200, 40))]
    for x, y, expected in corner_points:
        got = rgb(textured, x, y)
        if any(abs(got[i] - expected[i]) > 6 for i in range(3)):
            sys.exit(f"texture does not fill ({x},{y}): got {got}, expected {expected}")
        old = rgb(plain, x, y)
        if any(old[i] > 45 for i in range(3)):
            sys.exit(f"no-texture render is not the old dark backdrop at ({x},{y}): {old}")

    # AC: the texture sits behind the progress drawing: the filled bar is the same pixel as before.
    bar = rgb(plain, 600, 926)
    bar_textured = rgb(textured, 600, 926)
    if any(abs(bar[i] - bar_textured[i]) > 4 for i in range(3)):
        sys.exit(f"progress bar changed over the texture at (600,926): {bar} vs {bar_textured}")
    if bar[0] <= 100:
        sys.exit(f"the progress bar pixel at (600,926) is not the filled bar: {bar}")

    # The Vulkan HUD shader includes the same scene and must still compile to valid SPIR-V.
    glslang = shutil.which("glslangValidator")
    spirv_val = shutil.which("spirv-val")
    if glslang is None or spirv_val is None:
        sys.exit("glslangValidator and spirv-val are needed for the Vulkan HUD shader check")
    spirv = work / "vulkan_hud.frag.spv"
    compiled = subprocess.run(
        [glslang, "-V", "--target-env", "vulkan1.0", "-o", str(spirv),
         str(HEADLESS / "vulkan_hud.frag")],
        cwd=ROOT, capture_output=True, text=True, timeout=120)
    if compiled.returncode != 0:
        sys.stderr.write(compiled.stdout + compiled.stderr)
        sys.exit("headless/vulkan_hud.frag does not compile to Vulkan SPIR-V")
    validated = subprocess.run([spirv_val, "--target-env", "vulkan1.0", str(spirv)],
                               capture_output=True, text=True, timeout=120)
    if validated.returncode != 0:
        sys.stderr.write(validated.stdout + validated.stderr)
        sys.exit("headless/vulkan_hud.frag SPIR-V is not valid")

# The switch: read once at start, default off, in the read-once list and in the README.
holder = (HEADLESS / "loading_texture.h").read_text()
holder_code = squash(holder)
if '"EDEN_LOADING_TEXTURE"' not in holder or holder.count("std::getenv") != 1:
    sys.exit("loading_texture.h does not read EDEN_LOADING_TEXTURE exactly once")
if "static const bool on = Requested(std::getenv(kSwitch));" not in holder_code:
    sys.exit("loading_texture.h does not read EDEN_LOADING_TEXTURE once into a static")
if "EDEN_LOADING_TEXTURE" not in (HEADLESS / "game_env_file.h").read_text():
    sys.exit("headless/game_env_file.h does not list EDEN_LOADING_TEXTURE as read once at start")
if "EDEN_LOADING_TEXTURE" not in (ROOT / "README.md").read_text():
    sys.exit("README.md does not document EDEN_LOADING_TEXTURE")

# The shared shader samples the texture only when the backend sends one.
scene = (HEADLESS / "loading_scene.glsl").read_text()
scene_code = squash(scene)
if "sampler2D backdrop" not in scene_code or "bool has_backdrop" not in scene_code:
    sys.exit("loading_scene does not take a backdrop sampler and a flag")
if "if (has_backdrop) color = texture(backdrop, vec2(uv.x, 1.0 - uv.y + settle / size.y)).rgb;" not in scene_code:
    sys.exit("loading_scene does not sample the backdrop behind the progress drawing")

# OpenGL backend: binds one 1920x1080 GL texture when the switch is on and a card is present.
graphics = (HEADLESS / "graphics.cpp").read_text()
graphics_code = squash(graphics)
for needed in (
    '#include "loading_texture.h"',
    "loading_scene(gl_FragCoord.xy, size, seconds, state, backdrop, has_backdrop != 0, fade_in, settle)",
    "Eden::LoadingTexture::Enabled()",
    "Eden::LoadingTexture::Current()",
    "glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, Eden::LoadingTexture::kWidth, Eden::LoadingTexture::kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, card->rgba.data())",
    "glBindTexture(GL_TEXTURE_2D, loading_texture)",
    'glUniform1i(glGetUniformLocation(loading_program, "backdrop"), 0)',
    'glUniform1i(glGetUniformLocation(loading_program, "has_backdrop"), has_backdrop ? 1 : 0)',
):
    if needed not in graphics_code:
        sys.exit(f"headless/graphics.cpp is missing: {needed}")

# Vulkan backend: Binds one 1920x1080 image through the HUD descriptor set and tells the shader.
frag = (HEADLESS / "vulkan_hud.frag").read_text()
frag_code = squash(frag)
if "layout(set = 0, binding = 0) uniform sampler2D backdrop;" not in frag_code:
    sys.exit("vulkan_hud.frag does not declare the backdrop sampler")
if "loading_scene(vec2(gl_FragCoord.x, size.y - gl_FragCoord.y), size, float(text.loading - 1u) * 0.001, state, backdrop, glyphs[24] != 0u, fade_in, settle)" not in frag_code:
    sys.exit("vulkan_hud.frag does not pass the backdrop sampler and flag to loading_scene")
adapt = (ROOT / "Eglantine" / "src" / "video_core" / "renderer_vulkan" / "present" /
         "window_adapt_pass.cpp").read_text()
adapt_code = squash(adapt)
for needed in (
    '#include "loading_texture.h"',
    "Eden::LoadingTexture::Enabled()",
    "Eden::LoadingTexture::Current()",
    "CreateWrappedDescriptorPool(device, 1, 1)",
    "CreateWrappedDescriptorSetLayout(device, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}, VK_SHADER_STAGE_FRAGMENT_BIT)",
    "VK_FORMAT_R8G8B8A8_UNORM",
    "UploadImage(device, memory_allocator, scheduler, loading_image, {Eden::LoadingTexture::kWidth, Eden::LoadingTexture::kHeight}, VK_FORMAT_R8G8B8A8_UNORM, card->rgba)",
    "constants.glyphs[24] = has_loading_texture ? 1u : 0u;",
    "cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, hud_pipeline_layout, 0, hud_set, {})",
):
    if needed not in adapt_code:
        sys.exit(f"window_adapt_pass.cpp is missing: {needed}")

# The host check runs in make test and in the release workflow's host-tests job.
if 'python3 -B "$root/tools/check-loading-texture.py"' not in (ROOT / "tools" / "build-headless-host.sh").read_text():
    sys.exit("tools/build-headless-host.sh does not run check-loading-texture.py")
if "python3 -B tools/check-loading-texture.py" not in (ROOT / ".github" / "workflows" / "release.yml").read_text():
    sys.exit(".github/workflows/release.yml does not run check-loading-texture.py")

print("Loading texture PASS: both backends bind the 1920x1080 card behind the loading scene "
      f"(switch EDEN_LOADING_TEXTURE, default off), the no-texture render matches the reference "
      f"within {worst}/255 (mean {mean:.3f}), and the harness writes 1920x1080 PNGs")
