#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the refusal fit and the spare blocks (issue #145).

EDEN_UP_PACK_REFUSAL_FIT=1 asks for twice the refused allocation, rounded up to 2 MiB, with a
floor of 8 MiB. The pure arithmetic in src/refusal_fit.h is compiled and run on the host with
the switch off and on. The source check pins the switches: each is read once and defaults off,
the fit changes the recovery's ask only behind its switch, and the spare-block bank
(EDEN_UP_PACK_SPARE_BLOCKS) is filled at ServiceStart, used only after the pool refuses a block
in StoreAlloc, refilled from the packed slot's block, and emptied at ServiceStop. With both
switches off the old ask and StoreAlloc paths are unchanged.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "refusal_fit.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"
RECOVERY = ROOT / "Eglantine" / "src" / "video_core" / "eden_recovery.cpp"
README = ROOT / "README.md"


def squash(text):
    return re.sub(r"\s+", " ", text)


service = SERVICE.read_text()
service_code = squash(service)
recovery = RECOVERY.read_text()
recovery_code = squash(recovery)

TEST = r'''
#include "refusal_fit.h"

#include <cstdint>
#include <cstdio>
#include <limits>

using Eden::RefusalFit::Enabled;
using Eden::RefusalFit::MinimumBytes;
using Eden::RefusalFit::RoundedAsk;
using Eden::RefusalFit::SlotBytes;

static int Fail(const char* what, std::uint64_t got, std::uint64_t want) {
    std::fprintf(stderr, "FAIL: %s: got %llu, want %llu\n", what,
                 static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
    return 1;
}

int main() {
    constexpr std::uint64_t MiB = std::uint64_t{1} << 20;
    if (SlotBytes != 2 * MiB) return Fail("SlotBytes", SlotBytes, 2 * MiB);
    if (MinimumBytes != 8 * MiB) return Fail("MinimumBytes", MinimumBytes, 8 * MiB);
    // Floor of 8 MiB: refuse under 4 MiB, the doubled size stays under the floor.
    if (RoundedAsk(0) != 8 * MiB) return Fail("ask(0)", RoundedAsk(0), 8 * MiB);
    if (RoundedAsk(1 * MiB) != 8 * MiB) return Fail("ask(1 MiB)", RoundedAsk(1 * MiB), 8 * MiB);
    if (RoundedAsk(3 * MiB) != 8 * MiB) return Fail("ask(3 MiB)", RoundedAsk(3 * MiB), 8 * MiB);
    if (RoundedAsk(4 * MiB) != 8 * MiB) return Fail("ask(4 MiB)", RoundedAsk(4 * MiB), 8 * MiB);
    // Double and round up to 2 MiB.
    if (RoundedAsk(5 * MiB) != 10 * MiB) return Fail("ask(5 MiB)", RoundedAsk(5 * MiB), 10 * MiB);
    if (RoundedAsk(5 * MiB + 1) != 12 * MiB) return Fail("ask(5 MiB + 1)", RoundedAsk(5 * MiB + 1), 12 * MiB);
    if (RoundedAsk(6 * MiB) != 12 * MiB) return Fail("ask(6 MiB)", RoundedAsk(6 * MiB), 12 * MiB);
    if (RoundedAsk(6 * MiB + 1) != 14 * MiB) return Fail("ask(6 MiB + 1)", RoundedAsk(6 * MiB + 1), 14 * MiB);
    if (RoundedAsk(7 * MiB) != 14 * MiB) return Fail("ask(7 MiB)", RoundedAsk(7 * MiB), 14 * MiB);
    if (RoundedAsk(9 * MiB) != 18 * MiB) return Fail("ask(9 MiB)", RoundedAsk(9 * MiB), 18 * MiB);
    if (RoundedAsk(9 * MiB + 1) != 20 * MiB) return Fail("ask(9 MiB + 1)", RoundedAsk(9 * MiB + 1), 20 * MiB);
    if (RoundedAsk(16 * MiB) != 32 * MiB) return Fail("ask(16 MiB)", RoundedAsk(16 * MiB), 32 * MiB);
    if (RoundedAsk(100 * MiB) != 200 * MiB) return Fail("ask(100 MiB)", RoundedAsk(100 * MiB), 200 * MiB);
    // The result is always 2 MiB aligned, and an overflow stays at the largest aligned value.
    for (std::uint64_t refused = 0; refused <= 64 * MiB; refused += 128 * 1024) {
        const std::uint64_t asked = RoundedAsk(refused);
        if (asked % SlotBytes != 0) return Fail("aligned", asked, 0);
        if (asked < MinimumBytes) return Fail("floor", asked, MinimumBytes);
        if (refused != 0 && asked < refused) return Fail("at least refused", asked, refused);
    }
    constexpr std::uint64_t largest =
        std::numeric_limits<std::uint64_t>::max() & ~(SlotBytes - 1);
    if (RoundedAsk(std::numeric_limits<std::uint64_t>::max()) != largest)
        return Fail("overflow", RoundedAsk(std::numeric_limits<std::uint64_t>::max()), largest);
    if (RoundedAsk(largest / 2) != largest) return Fail("boundary", RoundedAsk(largest / 2), largest);
    std::printf("size rule ok enabled=%d\n", Enabled() ? 1 : 0);
    return 0;
}
'''

if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-refusal-fit-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "src"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("refusal fit check failed to compile")
    for value, expected in ((None, 0), ("1", 1), ("yes", 0)):
        env = dict(os.environ)
        if value is None:
            env.pop("EDEN_UP_PACK_REFUSAL_FIT", None)
        else:
            env["EDEN_UP_PACK_REFUSAL_FIT"] = value
        result = subprocess.run([str(work / "check")], capture_output=True, text=True,
                                timeout=60, env=env)
        marker = f"size rule ok enabled={expected}"
        if result.returncode != 0 or marker not in result.stdout:
            sys.stderr.write(result.stdout + result.stderr)
            sys.exit(f"refusal fit check failed for EDEN_UP_PACK_REFUSAL_FIT={value!r}: exit {result.returncode}")

# The refusal-fit switch: read once, exact "1", default off.
READ_ONCE_FIT = re.compile(
    r'static const bool enabled = \[\] \{ '
    r'const char\* value = std::getenv\("EDEN_UP_PACK_REFUSAL_FIT"\); '
    r"return value != nullptr && value\[0\] == '1' && value\[1\] == '\\0'; \}\(\);")
if not READ_ONCE_FIT.search(squash(HEADER.read_text())):
    sys.exit("src/refusal_fit.h does not read EDEN_UP_PACK_REFUSAL_FIT once, off by default")
if HEADER.read_text().count('getenv("EDEN_UP_PACK_REFUSAL_FIT")') != 1:
    sys.exit("EDEN_UP_PACK_REFUSAL_FIT is read more than once")

# The recovery uses the fit only behind its switch and keeps the old ask with it off.
if '#include "src/refusal_fit.h"' not in recovery:
    sys.exit("eden_recovery.cpp does not include src/refusal_fit.h")
if recovery.count("Eden::RefusalFit::Enabled()") != 1:
    sys.exit("eden_recovery.cpp does not read the refusal-fit switch once")
if "const bool fit = Eden::RefusalFit::Enabled();" not in recovery_code:
    sys.exit("eden_recovery.cpp does not resolve the refusal-fit switch")
if recovery.count("Eden::RefusalFit::RoundedAsk(") != 1:
    sys.exit("eden_recovery.cpp does not use RoundedAsk once")
if "if (fit) { want = std::max<std::uint64_t>(Eden::RefusalFit::RoundedAsk(needed), needed); }" not in recovery_code:
    sys.exit("the refusal-fit ask is not behind the switch")
old_want = ("std::clamp<std::uint64_t>(needed, std::uint64_t{16} << 20, "
            "std::uint64_t{128} << 20) + (std::uint64_t{16} << 20);")
if old_want not in recovery_code:
    sys.exit("the old ask changed for the switch-off path")
if "if (pieces) { want = std::max(want, needed); }" not in recovery_code:
    sys.exit("the pieces ask changed for the switch-off path")

# The spare-block switch: read once, default 0, filled at start and emptied at stop.
READ_ONCE_SPARE = re.compile(
    r'static const std::size_t goal = \[\] \{ '
    r'const char\* value = std::getenv\("EDEN_UP_PACK_SPARE_BLOCKS"\); '
    r"if \(value == nullptr \|\| value\[0\] == '\\0'\) return std::size_t\{0\}; "
    r"char\* end = nullptr; "
    r"const unsigned long asked = std::strtoul\(value, &end, 10\); "
    r"if \(end == nullptr \|\| \*end != '\\0'\) return std::size_t\{0\}; "
    r"return std::min<std::size_t>\(static_cast<std::size_t>\(asked\), PackSpareBlocks\); \}\(\);")
if not READ_ONCE_SPARE.search(service_code):
    sys.exit("src/guest_memory_service.inc does not read EDEN_UP_PACK_SPARE_BLOCKS once, off by default")
if service.count('getenv("EDEN_UP_PACK_SPARE_BLOCKS")') != 1:
    sys.exit("EDEN_UP_PACK_SPARE_BLOCKS is read more than once")
for needed_text in (
    "constexpr std::size_t PackSpareBlocks = 32;",
    "std::int64_t pack_spares[PackSpareBlocks];",
    "void FillPackSpares() noexcept {",
    "void EmptyPackSpares() noexcept {",
    "EDEN_UP_PACK_SPARE_BLOCKS target=%zu held=%zu block_bytes=%zu",
):
    if needed_text not in service_code:
        sys.exit(f"missing spare-block code: {needed_text}")
if "FillReserve(ReserveAtStart); FillPackSpares();" not in service_code:
    sys.exit("ServiceStart does not fill the spare-block bank")
if "EmptyReserve(); EmptyPackSpares();" not in service_code:
    sys.exit("ServiceStop does not empty the spare-block bank")

# StoreAlloc uses a spare only after the pool refuses a block, and refills it from the source.
alloc = re.search(r"void\* StoreAlloc\([^)]*\) noexcept \{.*?\n\}", service, re.S)
if not alloc:
    sys.exit("StoreAlloc is gone")
alloc_code = squash(alloc.group(0))
direct_pos = alloc_code.find("if (eden_direct_low(StoreBlock, StoreBlock, 12, &physical) != 0) {")
spare_pos = alloc_code.find("if (pack_spares_held != 0) {")
if direct_pos < 0 or spare_pos < 0 or spare_pos < direct_pos:
    sys.exit("StoreAlloc does not use the spare bank only after the pool refuses a block")
for needed_text in (
    "physical = pack_spares[--pack_spares_held];",
    "pack_spares[pack_spares_held++] = std::exchange(*donate, -1);",
    "} else if (donate == nullptr || *donate < 0) { return nullptr; } else { physical = std::exchange(*donate, -1); }",
):
    if needed_text not in alloc_code:
        sys.exit(f"StoreAlloc is missing the spare or old path: {needed_text}")

# Both switches are in the README switch table.
readme = README.read_text()
for switch in ("EDEN_UP_PACK_REFUSAL_FIT", "EDEN_UP_PACK_SPARE_BLOCKS"):
    if switch not in readme:
        sys.exit(f"README.md does not document {switch}")

print("Refusal fit PASS: double, round to 2 MiB, floor 8 MiB; the fit and spare-block switches "
      "are read once, default off, and the old paths hold with them off")
