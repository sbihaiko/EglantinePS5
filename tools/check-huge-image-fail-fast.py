#!/usr/bin/env python3
"""Host check of the record that stops the cache asking again for a huge image (headless/huge_image_failures.h)."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
code = r"""
#include "huge_image_failures.h"
#include <cassert>
#include <cstdint>
#include <cstdlib>

using namespace Eden::HugeImageFailFast;

int main() {
    // The switch is off unless the environment asks for it.
    unsetenv("EDEN_HUGE_IMAGE_FAIL_FAST");
    assert(!Enabled());

    // Huge is 32 Mi texels or more across all layers and depth, the EDEN_LARGE_IMAGE rule. The
    // classification takes no format, address or game, so the test can name none.
    assert(!IsHuge(8191, 4096, 1, 1));
    assert(IsHuge(8192, 4096, 1, 1));
    assert(IsHuge(4096, 4096, 1, 2)); // two layers
    assert(IsHuge(4096, 4096, 2, 1)); // two in depth
    assert(IsHuge(2048, 2048, 0, 8)); // a 2D image: depth 0 counts as 1
    assert(!IsHuge(2048, 2048, 0, 7));

    // Ocarina of Time's castle image: its shape keeps every field the rule names.
    const Shape big{0x12'3456'7800, 12288, 12288, 1, 1, 1, 42};
    const std::uint64_t host_bytes = 288ULL << 20;

    Registry failures;
    assert(!failures.ShouldSkip(big)); // nothing failed yet

    // One failed allocation is recorded with the host bytes it asked for. The next request for
    // the same address and shape gets no image and does not allocate.
    failures.RecordFailure(big, host_bytes);
    assert(failures.ShouldSkip(big));
    assert(failures.SkippedRequests() == 1);

    // A different address, format, level count, layer count or depth is a different shape.
    Shape other = big;
    other.address += 0x1000;
    assert(!failures.ShouldSkip(other));
    other = big;
    other.format = 43;
    assert(!failures.ShouldSkip(other));
    other = big;
    other.levels = 2;
    assert(!failures.ShouldSkip(other));
    other = big;
    other.layers = 2;
    assert(!failures.ShouldSkip(other));
    other = big;
    other.depth = 2;
    assert(!failures.ShouldSkip(other));

    // The record clears only when the pool's largest free block is larger than the image, so an
    // equal block keeps it and one byte more frees it: the next request tries the allocation once.
    failures.ClearCovered(host_bytes);
    assert(failures.ShouldSkip(big));
    failures.ClearCovered(host_bytes + 1);
    assert(!failures.ShouldSkip(big));
    assert(failures.Empty());

    // Records clear independently, each by its own host bytes.
    failures.RecordFailure(big, host_bytes);
    Shape small = big;
    small.address += 0x2000;
    failures.RecordFailure(small, 64ULL << 20);
    failures.ClearCovered((128ULL << 20) + 1);
    assert(!failures.ShouldSkip(small));
    assert(failures.ShouldSkip(big));
    failures.ClearCovered(host_bytes + 1);
    assert(failures.Empty());

    // A shape recorded twice keeps the newest failure's bytes.
    failures.RecordFailure(big, host_bytes);
    failures.RecordFailure(big, 64ULL << 20);
    failures.ClearCovered((64ULL << 20) + 1);
    assert(failures.Empty());

    // Only a true answer counts as a skipped request.
    assert(failures.SkippedRequests() == 3);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'huge-image-fail-fast'
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-I' + str(root / 'headless'), '-x', 'c++', '-',
                    '-o', str(exe)], input=code, text=True, check=True)
    subprocess.run([str(exe)], check=True)
print('Huge image fail-fast: PASS switch off by default, 32 Mi texel rule, shape match, '
      'code-covering clear and skipped count')
