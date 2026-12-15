#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""PS5 AudioOut readiness for nx2 sysmix (EDEN_PS5_SYSMIX_READY, issue #172).

Eden::AudioStream inherits SinkStream::IsReady(), which returns false. nx2 SysmixOutput::Open
asks the host stream IsReady() and returns ResultOperationFailed (0x499, printed 2153-0002) when
it is false; the guest calls SetTerminateResult(0x499) and aborts. Nintendo Switch Sports Resort
hit this at the opening movie while it opened its movie audio stream.

EDEN_PS5_SYSMIX_READY=1 reports an AudioStream ready while its AudioOut handle is open and it has
not failed. The switch is read once at start and defaults off, so unset keeps the old false
readiness. The pure decision in headless/audio_stream_ready.h is compiled and run here, and the
source check pins the override and the once-read switch.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "headless" / "audio_stream_ready.h"
DEVICES = ROOT / "headless" / "devices.h"
AUDIO = ROOT / "headless" / "audio.cpp"
ENV = ROOT / "headless" / "game_env_file.h"
README = ROOT / "README.md"

# Whitespace in the source is not a promise: compare the code with its runs of spaces made one.
def squash(text):
    return re.sub(r"\s+", " ", text)


devices = DEVICES.read_text()
audio = AUDIO.read_text()
devices_code = squash(devices)
audio_code = squash(audio)

stream_class = re.search(
    r"class AudioStream final : public AudioCore::Sink::SinkStream \{.*?\};", devices_code)
if stream_class is None or "bool IsReady() const override;" not in stream_class.group(0):
    sys.exit(
        "RED: AudioStream in headless/devices.h does not override SinkStream::IsReady(); "
        "nx2 SysmixOutput::Open returns ResultOperationFailed (0x499, printed 2153-0002)")

if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

TEST = r'''
#include "audio_stream_ready.h"

#include <cstdio>

using Eden::AudioOut::StreamReady;
using Eden::AudioOut::SwitchEnabled;

int main() {
    // The switch defaults off: only the exact value "1" turns it on.
    if (SwitchEnabled(nullptr) || SwitchEnabled("") || SwitchEnabled("0") ||
        SwitchEnabled("true") || SwitchEnabled("yes") || SwitchEnabled("1 ")) {
        std::puts("default: a value other than 1 turned the switch on");
        return 1;
    }
    if (!SwitchEnabled("1")) {
        std::puts("switch on: EDEN_PS5_SYSMIX_READY=1 did not turn the switch on");
        return 2;
    }
    // Switch off (the default): an open, healthy stream stays not ready, as the base returns.
    if (StreamReady(false, 5, false)) {
        std::puts("default: an AudioStream reported ready with the switch off");
        return 3;
    }
    // Switch on: ready only while the AudioOut handle is open and output has not failed.
    if (!StreamReady(true, 5, false)) {
        std::puts("switch on: an open, healthy AudioStream is not ready");
        return 4;
    }
    if (StreamReady(true, -1, false)) {
        std::puts("closed: a closed AudioStream reported ready");
        return 5;
    }
    if (StreamReady(true, 5, true)) {
        std::puts("failed: a failed AudioStream reported ready");
        return 6;
    }
    std::puts("ps5 sysmix ready PASS: EDEN_PS5_SYSMIX_READY=1 reports an open, healthy AudioStream ready");
    return 0;
}
'''

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-ps5-sysmix-ready-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "headless"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("ps5 sysmix ready check failed to compile")
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "ps5 sysmix ready PASS" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"ps5 sysmix ready check failed: exit {result.returncode}")

# The switch is read once per process, before AudioStream::IsReady uses it.
if audio_code.find("bool SysMixReadySwitch() {") > audio_code.find("bool AudioStream::IsReady() const {"):
    sys.exit("SysMixReadySwitch is defined after AudioStream::IsReady uses it")
READ_ONCE = re.compile(
    r'bool SysMixReadySwitch\(\) \{ static const bool enabled = '
    r'Eden::AudioOut::SwitchEnabled\(std::getenv\(Eden::AudioOut::kSwitch\)\); return enabled; \}')
if not READ_ONCE.search(audio_code):
    sys.exit("headless/audio.cpp does not read EDEN_PS5_SYSMIX_READY once, off by default")
if audio_code.count("getenv(Eden::AudioOut::kSwitch)") != 1:
    sys.exit("EDEN_PS5_SYSMIX_READY is read more than once in headless/audio.cpp")

# The stream reports ready only through the pure decision.
if "bool AudioStream::IsReady() const { return Eden::AudioOut::StreamReady(SysMixReadySwitch(), handle, failed.load()); }" not in audio_code:
    sys.exit("AudioStream::IsReady does not use the once-read switch and StreamReady")
if "bool IsReady() const override;" not in stream_class.group(0):
    sys.exit("AudioStream does not declare IsReady as an override")

# A game's switch file cannot change a switch read once at app start.
if '"EDEN_PS5_SYSMIX_READY"' not in ENV.read_text():
    sys.exit("headless/game_env_file.h does not list EDEN_PS5_SYSMIX_READY as read once at start")

if "EDEN_PS5_SYSMIX_READY" not in README.read_text():
    sys.exit("README.md does not document EDEN_PS5_SYSMIX_READY")

print("PS5 sysmix ready PASS: EDEN_PS5_SYSMIX_READY=1 reports an open, healthy AudioStream "
      "ready, off keeps SinkStream's false; the switch is read once, off by default, and "
      "documented in README.md")
