#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What a recovery takes back when the driver runs out of device memory (issue #18).

On the PC, with worked examples: without the switch, only what the pool lacks is taken and never
less than 64 MiB; with EDEN_CRAM_RECOVER_PIECES=1, the whole ask, so the 2 MiB pieces the driver's
allocator can use (tools/patch-radv-pieces.py) add up to it. Then the source: the switch is read
once and defaults off, wrote_mib reads the swap store's own counter, a try is not final while the
store can take pages, the retry is still bounded, and the recover line keeps every field it had,
in its order, and appends the four new ones.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
service = (root / 'src/guest_memory_service.inc').read_text()
recovery = (root / 'Eglantine/src/video_core/eden_recovery.cpp').read_text()

# Whitespace in the source is not a promise: compare the code with its runs of spaces made one.
def squash(text):
    return re.sub(r'\s+', ' ', text)


service_code = squash(service)
recovery_code = squash(recovery)

# The switch: one name in both files, read once, off unless it is 1.
READ_ONCE = re.compile(
    r'static const bool on = \[\] \{ '
    r'const char\* value = std::getenv\("EDEN_CRAM_RECOVER_PIECES"\); '
    r"return value != nullptr && value\[0\] == '1';")
for name, text in (('src/guest_memory_service.inc', service_code),
                   ('Eglantine/src/video_core/eden_recovery.cpp', recovery_code)):
    assert READ_ONCE.search(text), f'{name} does not read EDEN_CRAM_RECOVER_PIECES once, off by default'

# The retry behind the switch: no fixed three-try cap. A try is final only at the bound, or once
# the store has no room and the try wrote nothing (Eden::GuestMemory::PiecesRetryFinal).
assert 'RecoverPieces()' in recovery_code, 'the retry does not read the switch'
assert 'PiecesRetryFinal' in recovery_code, 'the retry does not use the store-limited ending rule'
assert 'attempt + 1 >= 3' not in recovery_code, \
    'the retry still stops after three tries with room in the store'

# AC3: wrote_mib is the store's own byte counter, read at the exact atomic the write path grows.
assert 'written_before = swap_written.load(' in service_code, \
    'written_before is not loaded from swap_written (to_file counts another counter)'
assert 'WrittenMiB(' in service_code, \
    'the recover line does not compute wrote_mib from the store counter'

# AC4: RecoverMemory reports whether the store still has room, and the retry reads it.
assert 'store_can_take' in service_code, 'RecoverMemory does not report whether the store has room'
assert 'eden_memory_recover_store_can_take' in service_code, 'the store-room report has no C export'
assert 'eden_memory_recover_store_can_take' in recovery_code, \
    'the retry does not read the store-room report'

# One decision point: the target is chosen only in guest_recovery_plan.h, which the PC check
# compiles. No second branch in RecoverMemory may decide how many bytes it takes.
assert service.count('RecoverTarget(') == 1, 'RecoverMemory decides the target in more than one place'
assert 'bytes = ::Eden::GuestMemory::RecoverTarget(asked, pool_free' in service_code, \
    'RecoverMemory does not take its bytes from RecoverTarget'
assert 'asked - pool_free' not in service, 'a second target branch lives in RecoverMemory'

# The recover line: every old field stays, in its order; the four new ones follow them.
line = re.search(r'"EDEN_CRAM_PACK recover%s asked=.*?\\n"', service, re.S)
assert line, 'the recover line is gone'
line = line.group(0)
keep = ['asked=', 'pool_free=', 'packed=', 'idle_blocks=', 'to_swap=', 'last_resort=',
        'swap_written=', 'candidates=']
places = [line.index(field) for field in keep]
assert places == sorted(places), 'an existing field was renamed, removed or reordered'
for field in ('ask_mib=', 'run_before_mib=', 'run_after_mib=', 'wrote_mib='):
    assert line.index(field) > line.index('candidates='), f'{field} is not appended to the line'
assert [line.index(field) for field in ('ask_mib=', 'run_before_mib=', 'run_after_mib=', 'wrote_mib=')] == \
       sorted(line.index(field) for field in ('ask_mib=', 'run_before_mib=', 'run_after_mib=', 'wrote_mib=')), \
       'the new fields are not appended in order'

TEST = r'''
#include "guest_recovery_plan.h"
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
using Eden::GuestMemory::PiecesRetryFinal;
using Eden::GuestMemory::RecoverTarget;
using Eden::GuestMemory::WrittenMiB;
#define REQUIRE(what) do { if (!(what)) { std::fprintf(stderr, "recover pieces check failed at line %d: %s\n", __LINE__, #what); return 1; } } while (0)
int main() {
    constexpr std::size_t MiB = std::size_t{1} << 20;
    // Without the switch the old rule holds: only what the pool lacks, and never under 64 MiB.
    REQUIRE(RecoverTarget(80 * MiB, 30 * MiB, false) == 64 * MiB); // 50 MiB, raised to the floor
    REQUIRE(RecoverTarget(96 * MiB, 16 * MiB, false) == 80 * MiB); // 80 MiB, above the floor
    REQUIRE(RecoverTarget(80 * MiB, 0, false) == 80 * MiB);        // nothing free, the whole ask
    REQUIRE(RecoverTarget(32 * MiB, 30 * MiB, false) == 32 * MiB); // a small ask is not reduced
    // With the switch the whole ask is taken: the pieces the recovery frees add up to it.
    REQUIRE(RecoverTarget(80 * MiB, 30 * MiB, true) == 80 * MiB);
    REQUIRE(RecoverTarget(64 * MiB, 62 * MiB, true) == 64 * MiB);
    REQUIRE(RecoverTarget(32 * MiB, 30 * MiB, true) == 32 * MiB);
    REQUIRE(RecoverTarget(560 * MiB, 512 * MiB, true) == 560 * MiB);
    // AC3: wrote_mib is the store's bytes written, read before and after at the same atomic. A
    // recovery that pages 64 MiB reports 64 MiB, even when other writes came before it.
    REQUIRE(WrittenMiB(0, std::uint64_t{64} << 20) == 64);
    REQUIRE(WrittenMiB(std::uint64_t{5} << 20, std::uint64_t{69} << 20) == 64);
    REQUIRE(WrittenMiB(std::uint64_t{10} << 20, std::uint64_t{5} << 20) == 0); // a store that starts over
    // AC4: with the switch a try is not final while the store can take pages, at any attempt. It is
    // final once the store is full and the try wrote nothing, or at the hard bound.
    REQUIRE(!PiecesRetryFinal(0, 512, false, false)); // the three tries are always made
    REQUIRE(!PiecesRetryFinal(2, 512, true, false));   // the third try, the store still has room
    REQUIRE(!PiecesRetryFinal(2, 512, false, true));   // the store is full, but it wrote more
    REQUIRE(PiecesRetryFinal(2, 512, false, false));   // the store is full and it wrote nothing
    REQUIRE(PiecesRetryFinal(511, 512, true, true));   // the bound ends it
    std::puts("ok");
    return 0;
}
'''

compiler = next((c for c in (os.environ.get('CXX'), 'clang++-18', 'clang++') if c and shutil.which(c)), None)
assert compiler, 'no C++ compiler found (CXX, clang++-18 or clang++)'
with tempfile.TemporaryDirectory(prefix='eden-recover-') as work:
    work = pathlib.Path(work)
    (work / 'check.cpp').write_text(TEST)
    binary = work / 'check'
    subprocess.run([compiler, '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'src'), str(work / 'check.cpp'), '-o', str(binary)], check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or 'ok' not in result.stdout:
        sys.stderr.write(result.stderr[-3000:])
        sys.exit(f'recover pieces check failed: exit {result.returncode}')
print('Recover pieces PASS: the old reduction without the switch, the whole ask in pieces with it; '
      'the switch read once and off by default, wrote_mib from the store counter, a try final only '
      'when the store is full and wrote nothing, the retry bounded, the recover line extended')
