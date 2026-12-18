#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the fault handler's last-resort reclaim of Own slots (issue #197).

A written slot faults; the fault handler (HandleGuestWriteFault) locks the slot and calls
WaitForBlock, which calls RecoverMemory(2 * SparseSlot, false, false, 0, 0) every 20 ms for up
to 2 s. That is neither a waiting request (driver=false, wait=false), so the own-slot last
resort (EDEN_SWAP_LAST_RESORT_OWN_S) never ran for it: with the pool nearly full and no Idle
slot old enough, the wait failed and the refused write reached the SIGSEGV handler.

EDEN_SWAP_FAULT_LAST_RESORT_OWN_S (0: off) gives that wait the same reclaim, with its own cold
limit. The pure gate in src/fault_reclaim.h is compiled and run on the host with both switches
off and on: the old waiting request keeps its switch, the fault handler gets 0 with its switch
off and the new limit with it on, and every other call takes nothing. The source check then
pins the seam in src/guest_memory_service.inc: the new switch is read once and defaults to 0,
the old switch is unchanged, WaitForBlock's call is unchanged, and the switch is documented in
README.md and docs/GUEST-MEMORY-SWAP.md.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "fault_reclaim.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"
PAGES = ROOT / "src" / "memory_pages.cpp"
README = ROOT / "README.md"
DOC = ROOT / "docs" / "GUEST-MEMORY-SWAP.md"

# Whitespace in the source is not a promise: compare the code with its runs of spaces made one.
def squash(text):
    return re.sub(r"\s+", " ", text)


service = SERVICE.read_text()
service_code = squash(service)

TEST = r'''
#include "fault_reclaim.h"

#include <cstddef>
#include <cstdio>

using Eden::GuestMemory::FaultReclaim::OwnColdSeconds;

static int Fail(const char* what, std::size_t got, std::size_t want) {
    std::fprintf(stderr, "FAIL: %s: got %zu, want %zu\n", what, got, want);
    return 1;
}

int main() {
    constexpr std::size_t MiB = std::size_t{1} << 20;
    constexpr std::size_t Slot = 2 * MiB;
    // Issue #197: a written slot's fault handler waits for a block (driver=false, wait=false)
    // while the pool is short of a 4 MiB ask. Both switches off: no Own slot is taken.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, false, false, 0, 0); got != 0)
        return Fail("fault wait, switches off", got, 0);
    // With EDEN_SWAP_FAULT_LAST_RESORT_OWN_S=30 the wait takes Own slots unwritten for 30 s.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, false, false, 0, 30); got != 30)
        return Fail("fault wait, fault switch 30", got, 30);
    // EDEN_SWAP_LAST_RESORT_OWN_S alone still does nothing for the fault handler.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, false, false, 30, 0); got != 0)
        return Fail("fault wait, request switch only", got, 0);
    // A waiting request (driver && wait) keeps using EDEN_SWAP_LAST_RESORT_OWN_S.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, true, true, 30, 0); got != 30)
        return Fail("request wait, request switch 30", got, 30);
    // The fault switch does not change a waiting request whose own switch is off.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, true, true, 0, 30); got != 0)
        return Fail("request wait, fault switch only", got, 0);
    // Calls that are neither (eden_memory_recover_try, the keeper) take nothing.
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, true, false, 30, 30); got != 0)
        return Fail("try, both switches 30", got, 0);
    if (const std::size_t got = OwnColdSeconds(true, false, 0, 0, 2 * Slot, false, true, 30, 30); got != 0)
        return Fail("fault with wait, both switches 30", got, 0);
    // The other stops hold for the fault handler as they do for a request.
    if (const std::size_t got = OwnColdSeconds(false, false, 0, 0, 2 * Slot, false, false, 0, 30); got != 0)
        return Fail("idle off", got, 0);
    if (const std::size_t got = OwnColdSeconds(true, true, 0, 0, 2 * Slot, false, false, 0, 30); got != 0)
        return Fail("deadline cut", got, 0);
    if (const std::size_t got = OwnColdSeconds(true, false, 2 * Slot, 2 * Slot, 2 * Slot, false, false, 0, 30); got != 0)
        return Fail("enough freed and given", got, 0);
    if (const std::size_t got = OwnColdSeconds(true, false, 2 * Slot, 0, 3 * Slot, false, false, 0, 30); got != 30)
        return Fail("still short", got, 30);
    std::puts("fault reclaim ok");
    return 0;
}
'''

if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-fault-reclaim-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "src"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("fault reclaim check failed to compile")
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "fault reclaim ok" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"fault reclaim check failed: exit {result.returncode}")

# The new switch: read once, default 0, and defined after EnvOr.
if "std::size_t EnvOr(" not in service:
    sys.exit("EnvOr is gone from src/guest_memory_service.inc")
if service.find("std::size_t FaultOwnColdSeconds()") < service.find("std::size_t EnvOr("):
    sys.exit("FaultOwnColdSeconds is not defined after EnvOr")
READ_ONCE_FAULT = re.compile(
    r'static const std::size_t seconds = EnvOr\("EDEN_SWAP_FAULT_LAST_RESORT_OWN_S", 0\);')
if not READ_ONCE_FAULT.search(service_code):
    sys.exit("src/guest_memory_service.inc does not read EDEN_SWAP_FAULT_LAST_RESORT_OWN_S once, off by default")
if service.count('getenv("EDEN_SWAP_FAULT_LAST_RESORT_OWN_S")') != 0:
    sys.exit("EDEN_SWAP_FAULT_LAST_RESORT_OWN_S is read outside EnvOr")
if service.count('"EDEN_SWAP_FAULT_LAST_RESORT_OWN_S"') != 1:
    sys.exit("EDEN_SWAP_FAULT_LAST_RESORT_OWN_S is named more than once in src/guest_memory_service.inc")

# The old switch is still read once as before, and WaitForBlock's call is unchanged.
if service.count('EnvOr("EDEN_SWAP_LAST_RESORT_OWN_S", 0)') != 1:
    sys.exit("EDEN_SWAP_LAST_RESORT_OWN_S is no longer read once")
if "static const std::size_t seconds = EnvOr(\"EDEN_SWAP_LAST_RESORT_OWN_S\", 0);" not in service_code:
    sys.exit("EDEN_SWAP_LAST_RESORT_OWN_S is no longer cached once in RequestOwnColdSeconds")
if "if (RecoverMemory(2 * SparseSlot, false, false, 0, 0) == 0) {" not in service_code:
    sys.exit("WaitForBlock no longer calls RecoverMemory(2 * SparseSlot, false, false, 0, 0)")
if "Refused(address, 2, state);" not in service_code:
    sys.exit("the fault handler no longer records a refusal with why=2")

# The reclaim gate is the pure header's, called once, and the old condition is gone.
if '#include "fault_reclaim.h"' not in PAGES.read_text():
    sys.exit("src/memory_pages.cpp does not include fault_reclaim.h")
if 'if (idle_mode && driver && wait && !cut && freed + given < bytes) {' in service_code:
    sys.exit("the old driver-only condition still guards the own-slot reclaim")
if service.count("::Eden::GuestMemory::FaultReclaim::OwnColdSeconds(") != 1:
    sys.exit("RecoverMemory does not call FaultReclaim::OwnColdSeconds once")
CALL = re.compile(
    r'const std::size_t own_cold = ::Eden::GuestMemory::FaultReclaim::OwnColdSeconds\( '
    r'idle_mode, cut, freed, given, bytes, driver, wait, '
    r'driver && wait \? RequestOwnColdSeconds\(\) : 0, '
    r'!driver && !wait \? FaultOwnColdSeconds\(\) : 0\);')
if not CALL.search(service_code):
    sys.exit("RecoverMemory does not gate the own-slot reclaim through FaultReclaim::OwnColdSeconds")
if "if (own_cold != 0) {" not in service_code or "if (own_at != now) {" not in service_code:
    sys.exit("the own-slot reclaim is not behind own_cold and once a second")
if "EDEN_CRAM_PACK last_resort_own short=%zuMiB took=%zuMiB to_swap=%zuMiB looked=%zu cold_s=%zu%s" not in service_code:
    sys.exit("the last_resort_own line changed")

# Both doc places name the switch.
for path in (README, DOC):
    if "EDEN_SWAP_FAULT_LAST_RESORT_OWN_S" not in path.read_text():
        sys.exit(f"{path.relative_to(ROOT)} does not document EDEN_SWAP_FAULT_LAST_RESORT_OWN_S")

print("Fault reclaim PASS: the fault handler's wait takes Own slots behind "
      "EDEN_SWAP_FAULT_LAST_RESORT_OWN_S, off by default; a waiting request keeps "
      "EDEN_SWAP_LAST_RESORT_OWN_S; the new switch is read once and documented")
