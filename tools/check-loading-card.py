#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the per-game loading card composed on the CPU (#221).

The card holds the game's cover on a Switch case in perspective, the left column of facts read
from the IGDB cache, and the collection block. The test renders it through the offline loading
harness and compares the render with the reference capture. It also runs the C++ check of the
card's layout (headless/loading_card_check.cpp).
"""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADLESS = ROOT / "headless"
FIXTURES = ROOT / "fixtures" / "loading_card"
REFERENCE = ROOT / "tools" / "loading_reference" / "card_switch.png"
REQUIRED = (
    HEADLESS / "loading_card.h",
    HEADLESS / "loading_card_check.cpp",
    FIXTURES / "0a1b2c3d.tga",
    FIXTURES / "0a1b2c3d.json",
    REFERENCE,
)

missing = [str(path.relative_to(ROOT)) for path in REQUIRED if not path.exists()]
if missing:
    print("RED: missing " + ", ".join(missing))
    sys.exit(1)

compiler = next((c for c in (shutil.which("clang++"), shutil.which("g++")) if c), None)
if compiler is None:
    sys.exit("no C++ compiler found")

with tempfile.TemporaryDirectory(prefix="eden-loading-card-") as work_dir:
    binary = pathlib.Path(work_dir) / "loading_card_check"
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(HEADLESS),
         "-I", str(ROOT / "tools" / "launcher" / "stb"), str(HEADLESS / "loading_card_check.cpp"),
         "-o", str(binary)],
        capture_output=True, text=True, timeout=180)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("loading_card_check.cpp does not compile")
    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
    sys.stdout.write(run.stdout)
    if run.returncode != 0:
        sys.stderr.write(run.stderr)
        sys.exit("loading card layout check failed")

def read_png_rgb(path):
    """Decodes the harness's 8-bit RGBA PNG into rows of bytes (RGBA)."""
    import struct
    import zlib

    data = path.read_bytes()
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            width, height = struct.unpack(">II", chunk[:8])
        elif tag == b"IDAT":
            idat += chunk
    raw = zlib.decompress(idat)
    stride = width * 4
    rows, previous, offset = [], bytearray(stride), 0
    for _ in range(height):
        kind = raw[offset]
        offset += 1
        current = bytearray(raw[offset:offset + stride])
        offset += stride
        for i in range(stride):
            left = current[i - 4] if i >= 4 else 0
            up = previous[i]
            upleft = previous[i - 4] if i >= 4 else 0
            if kind == 1:
                current[i] = (current[i] + left) & 255
            elif kind == 2:
                current[i] = (current[i] + up) & 255
            elif kind == 3:
                current[i] = (current[i] + ((left + up) >> 1)) & 255
            elif kind == 4:
                p = left + up - upleft
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - upleft)
                pred = left if pa <= pb and pa <= pc else (up if pb <= pc else upleft)
                current[i] = (current[i] + pred) & 255
        rows.append(bytes(current))
        previous = current
    return width, height, rows


rendered = pathlib.Path(tempfile.mkdtemp(prefix="eden-loading-card-render-")) / "card.png"
env = dict(os.environ, EDEN_LOADING_CARD="1")
render = subprocess.run(
    ["bash", "tools/loading-harness.sh", "--cover", str(FIXTURES / "0a1b2c3d.tga"),
     "--position", "3/120", "--out", str(rendered)],
    cwd=ROOT, env=env, capture_output=True, text=True, timeout=300)
if render.returncode != 0:
    sys.stderr.write(render.stdout + render.stderr)
    sys.exit("the offline harness did not render the Switch card")

width, height, got = read_png_rgb(rendered)
ref_width, ref_height, want = read_png_rgb(REFERENCE)
if (width, height) != (1920, 1080) or (ref_width, ref_height) != (1920, 1080):
    sys.exit("a card render is not 1920x1080")

worst, total = 0, 0
for y in range(height):
    a, b = want[y], got[y]
    if a == b:
        continue
    for offset in range(0, width * 4, 4):
        for channel in range(3):
            d = abs(a[offset + channel] - b[offset + channel])
            total += d
            worst = max(worst, d)
mean = total / (width * height * 3)
if worst > 6 or mean > 1.5:
    sys.exit(f"the Switch card render differs from the reference: max channel diff {worst}, mean {mean:.3f}")

print(f"Loading card PASS: the Switch card matches the reference within {worst}/255 (mean {mean:.3f})")
