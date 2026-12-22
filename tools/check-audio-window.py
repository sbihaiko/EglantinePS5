#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""AudioOut window counters (EDEN_AUDIO_WINDOW, issue #244).

With EDEN_AUDIO_WINDOW=1 the AudioOut worker prints one line on stderr about every 5 s, next to
EDEN_CPU_FRAME:

  EDEN_AUDIO_WINDOW window_ms=5000 calls=938 late=0 max_gap_ms=5.61 empty=0 zero_frames=0

The pure window arithmetic in headless/audio_window.h is compiled and run here with hand-computed
values. The source check pins the switch, the once-read override, the worker calls, the read-once
list, the README entry and the CI registration.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "headless" / "audio_window.h"
AUDIO = ROOT / "headless" / "audio.cpp"
ENV = ROOT / "headless" / "game_env_file.h"
README = ROOT / "README.md"
RELEASE = ROOT / ".github" / "workflows" / "release.yml"

if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

# Expected values are worked out by hand: a grain is 256 frames at 48 kHz, 5 333 333 ns, and a
# late gap is 1.5 grains, 8 000 000 ns.
TEST = r'''
#include "audio_window.h"

#include <cstdio>
#include <cstring>

using namespace Eden::AudioWindow;

int main() {
    if (SwitchEnabled(nullptr) || SwitchEnabled("") || SwitchEnabled("0") ||
        SwitchEnabled("true") || SwitchEnabled("1 ")) {
        std::puts("default: a value other than 1 turned the switch on");
        return 1;
    }
    if (!SwitchEnabled("1")) {
        std::puts("switch on: EDEN_AUDIO_WINDOW=1 did not turn the switch on");
        return 2;
    }
    const std::uint64_t late = LateGapNs(256, 48000);
    if (late != 8000000) {
        std::printf("late gap: expected 8000000 ns, got %llu\n", (unsigned long long)late);
        return 3;
    }

    Window window = Open(0);
    Record(window, 5333333, false, 0, late);
    Record(window, 20000000, true, 256, late);
    Record(window, 25333333, false, 100, late);
    if (window.calls != 3 || window.late != 1 || window.max_gap_ns != 14666667 ||
        window.empty != 1 || window.zero_frames != 356) {
        std::printf("record: calls=%llu late=%llu max_gap=%llu empty=%llu zero=%llu\n",
                    (unsigned long long)window.calls, (unsigned long long)window.late,
                    (unsigned long long)window.max_gap_ns, (unsigned long long)window.empty,
                    (unsigned long long)window.zero_frames);
        return 4;
    }
    if (Due(window, 4999999999ULL)) {
        std::puts("due: a window closed before 5 s");
        return 5;
    }
    if (!Due(window, 5000000000ULL)) {
        std::puts("due: a window did not close at 5 s");
        return 6;
    }

    char line[256];
    Format(line, sizeof(line), window, 5000000000ULL);
    const char expected[] =
        "EDEN_AUDIO_WINDOW window_ms=5000 calls=3 late=1 max_gap_ms=14.67 empty=1 zero_frames=356\n";
    if (std::strcmp(line, expected) != 0) {
        std::printf("format: got %s", line);
        return 7;
    }

    Window next = Next(window, 5000000000ULL);
    Record(next, 34333333, false, 0, late);
    if (next.calls != 1 || next.late != 1 || next.max_gap_ns != 9000000) {
        std::puts("next: the gap across the window boundary was not carried over");
        return 8;
    }

    std::puts("audio window PASS: EDEN_AUDIO_WINDOW arithmetic matches the hand-worked values");
    return 0;
}
'''

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-audio-window-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "headless"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("audio window check failed to compile")
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "audio window PASS" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"audio window check failed: exit {result.returncode}")


def squash(text):
    return re.sub(r"\s+", " ", text)


audio_code = squash(AUDIO.read_text())

# The switch is read once per process, off unless EDEN_AUDIO_WINDOW is exactly 1.
READ_ONCE = squash(
    "static const bool enabled = AudioWindow::SwitchEnabled(std::getenv(AudioWindow::kSwitch));")
if READ_ONCE not in audio_code:
    sys.exit("headless/audio.cpp does not read EDEN_AUDIO_WINDOW once in a static initializer")
if audio_code.count("getenv(AudioWindow::kSwitch)") != 1:
    sys.exit("EDEN_AUDIO_WINDOW is read more than once in headless/audio.cpp")
if '#include "audio_window.h"' not in audio_code:
    sys.exit("headless/audio.cpp does not include audio_window.h")

# The worker records every output call and prints the window when it is due.
for call in ("AudioWindow::Record(", "AudioWindow::Due(", "AudioWindow::Format(",
             "AudioWindow::Next(", "AudioWindow::MonotonicNs()"):
    if call not in audio_code:
        sys.exit(f"headless/audio.cpp does not call {call}")

if '"EDEN_AUDIO_WINDOW"' not in ENV.read_text():
    sys.exit("headless/game_env_file.h does not list EDEN_AUDIO_WINDOW as read once at start")

if "EDEN_AUDIO_WINDOW" not in README.read_text():
    sys.exit("README.md does not document EDEN_AUDIO_WINDOW")

if "python3 -B tools/check-audio-window.py" not in RELEASE.read_text():
    sys.exit(".github/workflows/release.yml does not run tools/check-audio-window.py")

print("audio window PASS: EDEN_AUDIO_WINDOW arithmetic matches the hand-worked values; the "
      "switch is read once, off by default, wired into the AudioOut worker, listed and "
      "documented, and run in CI")
