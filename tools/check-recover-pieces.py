#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What a recovery takes back when the driver runs out of device memory (issue #18).

On the PC, with worked examples: without the switch, only what the pool lacks is taken and never
less than 64 MiB; with EDEN_CRAM_RECOVER_PIECES=1, the whole ask, so the 2 MiB pieces the driver's
allocator can use (tools/patch-radv-pieces.py) add up to it. Then the source: the switch is read
once and defaults off, the retry is capped at three tries behind it, and the recover line keeps
every field it had, in its order, and appends the four new ones.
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

# The switch: one name in both files, read once, off unless it is 1.
READ_ONCE = re.compile(
    r'static const bool on = \[\]\s*\{\s*'
    r'const char\* value = std::getenv\("EDEN_CRAM_RECOVER_PIECES"\);\s*'
    r"return value != nullptr && value\[0\] == '1';")
for name, text in (('src/guest_memory_service.inc', service),
                   ('Eglantine/src/video_core/eden_recovery.cpp', recovery)):
    assert READ_ONCE.search(text), f'{name} does not read EDEN_CRAM_RECOVER_PIECES once, off by default'

# The retry behind the switch: at most three tries.
assert 'RecoverPieces()' in recovery, 'the retry does not read the switch'
assert 'attempt + 1 >= 3' in recovery, 'the retry is not capped at three tries behind the switch'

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
using Eden::GuestMemory::RecoverTarget;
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
      'the switch read once and off by default, the retry capped at three, the recover line extended')
