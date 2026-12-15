#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the scanner-off switch (EDEN_CRAM_SCAN_OFF, issue #145).

EDEN_CRAM_SCAN_OFF=1 stops only the scanner thread's pass (ScanPass); the guest memory service
stays on and still answers a fault. The pure gate in src/scanner_switch.h is compiled and run on
the host: with the switch on the service stays on and the pass stops, while with the switch unset
both behave as before. The source check then pins the seam in src/guest_memory_service.inc: the
switch is read once and defaults off, ServiceStart still runs the self-test and publishes the
fault handler, the scanner thread still starts, and only its ScanPass call is behind the gate.
The switch is documented in the README switch table.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "scanner_switch.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"
README = ROOT / "README.md"

# Whitespace in the source is not a promise: compare the code with its runs of spaces made one.
def squash(text):
    return re.sub(r"\s+", " ", text)


service = SERVICE.read_text()
service_code = squash(service)

TEST = r'''
#include "scanner_switch.h"

#include <cstdio>

using Eden::GuestMemory::ResolveScannerGate;
using Eden::GuestMemory::ScannerGate;

int main() {
    // Switch off (the default): both the service and its scanner pass behave as before.
    constexpr ScannerGate old = ResolveScannerGate(true, true, false);
    if (!old.service || !old.scan_pass) {
        std::puts("default: the service or its scanner pass is off");
        return 1;
    }
    // Switch on: the service stays on and answers, only the scanner pass is off.
    constexpr ScannerGate off = ResolveScannerGate(true, true, true);
    if (!off.service) {
        std::puts("scanner off: the service did not stay on");
        return 2;
    }
    if (off.scan_pass) {
        std::puts("scanner off: the scanner pass still runs");
        return 3;
    }
    // A dev setting that asks for no scan still leaves the service on.
    constexpr ScannerGate dev = ResolveScannerGate(true, false, false);
    if (!dev.service || dev.scan_pass) {
        std::puts("dev no-scan: the service or the pass is wrong");
        return 4;
    }
    // The service itself off stays off, with the scanner switch either way.
    constexpr ScannerGate no_service = ResolveScannerGate(false, true, false);
    constexpr ScannerGate no_service_off = ResolveScannerGate(false, true, true);
    if (no_service.service || no_service.scan_pass || no_service_off.service || no_service_off.scan_pass) {
        std::puts("service off: a service or pass stayed on");
        return 5;
    }
    std::puts("scanner off service answers ok");
    return 0;
}
'''

if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-scanner-off-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "src"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("scanner switch check failed to compile")
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "scanner off service answers ok" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"scanner switch check failed: exit {result.returncode}")

# The switch: read once, exact "1", default off, and defined before ScannerLoop uses it.
if service.find("bool ScannerOff() noexcept {") > service.find("void ScannerLoop(SparseRange* range) {"):
    sys.exit("ScannerOff is defined after ScannerLoop uses it")
READ_ONCE = re.compile(
    r'static const bool off = \[\] \{ '
    r'const char\* value = std::getenv\("EDEN_CRAM_SCAN_OFF"\); '
    r"return value != nullptr && value\[0\] == '1' && value\[1\] == '\\0'; \}\(\);")
if not READ_ONCE.search(service_code):
    sys.exit("src/guest_memory_service.inc does not read EDEN_CRAM_SCAN_OFF once, off by default")
if service.count('getenv("EDEN_CRAM_SCAN_OFF")') != 1:
    sys.exit("EDEN_CRAM_SCAN_OFF is read more than once in src/guest_memory_service.inc")

# ServiceStart uses the gate but keeps the service, the self-test, the range and the fault handler.
if "const auto gate = ::Eden::GuestMemory::ResolveScannerGate( service_requested.load(" not in service_code:
    sys.exit("ServiceStart does not resolve the scanner gate")
if "if (!gate.service || !ServiceAvailable() || !AddStates(range))" not in service_code:
    sys.exit("ServiceStart does not keep the service on independently of the scanner switch")
if "service_range.store(&range," not in service_code:
    sys.exit("ServiceStart does not publish the service range")
if "Eden::Fastmem::guest_write_fault.store(&HandleGuestWriteFault," not in service_code:
    sys.exit("ServiceStart does not install the write-fault handler")
if "scanner = std::thread(ScannerLoop, &range);" not in service_code:
    sys.exit("ServiceStart does not start the scanner thread")
if "EDEN_CRAM on: scan=%d dedup=%d fine=%d reserve=%zuMiB" not in service_code:
    sys.exit("the service start line changed")
if "gate.scan_pass ? 1 : 0" not in service_code:
    sys.exit("the service start line does not report the effective scanner state")

# The scanner thread still runs but ScanPass is behind the gate.
if "const auto gate = ::Eden::GuestMemory::ResolveScannerGate( service_range.load(" not in service_code:
    sys.exit("ScannerLoop does not resolve the scanner gate")
if "if (gate.scan_pass) ScanPass(*range);" not in service_code:
    sys.exit("ScanPass is not behind the scanner gate")

# The switch is in the README switch table.
if "EDEN_CRAM_SCAN_OFF" not in README.read_text():
    sys.exit("README.md does not document EDEN_CRAM_SCAN_OFF")

print("Scanner off PASS: the service stays on and answers with EDEN_CRAM_SCAN_OFF=1, the scanner "
      "pass stops; the switch is read once, off by default, and documented in README.md")
