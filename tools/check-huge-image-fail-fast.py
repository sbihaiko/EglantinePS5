#!/usr/bin/env python3
"""Host check of the record that stops the cache asking again for a huge image
(Eglantine/src/video_core/huge_image_failures.h), and of the two places that use it:
the allocator guard and the texture cache's record and skip sites."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
header = root / 'Eglantine/src/video_core/huge_image_failures.h'
texture_cache = (root / 'Eglantine/src/video_core/texture_cache/texture_cache.h').read_text()
vk_texture_cache = (root / 'Eglantine/src/video_core/renderer_vulkan/vk_texture_cache.cpp').read_text()
allocator = (root / 'Eglantine/src/video_core/vulkan_common/vulkan_memory_allocator.cpp').read_text()
sources = texture_cache + vk_texture_cache + allocator

problems = []
def check(condition, message):
    if not condition:
        problems.append(message)

# The header belongs to the core's include tree: the renderer sources are built with the release
# workflow's include set, and headless/ is not part of it.
check(header.is_file(), f'{header.relative_to(root)} is missing (the header belongs under video_core)')
check(not (root / 'headless/huge_image_failures.h').exists(),
      'headless/huge_image_failures.h still exists: renderer sources cannot include it')
for relative in ('Eglantine/src/video_core/texture_cache/texture_cache.h',
                 'Eglantine/src/video_core/renderer_vulkan/vk_texture_cache.cpp',
                 'Eglantine/src/video_core/vulkan_common/vulkan_memory_allocator.cpp'):
    check('#include "video_core/huge_image_failures.h"' in (root / relative).read_text(),
          f'{relative} does not include video_core/huge_image_failures.h')
check('"huge_image_failures.h"' not in re.sub(r'#include "video_core/huge_image_failures.h"', '', sources),
      'a source still includes the header by its old unqualified name')

# The clear rule compares the failed image's host bytes with the pool's largest single free block.
# graphics_memory_free is the larger of that block and the pool's free 2 MiB pieces, so a
# fragmented heap could clear a record no single allocation can satisfy.
check('graphics_memory_largest_block' in texture_cache,
      'the clear rule does not read the pool\'s largest free block hook')
check('graphics_memory_free' not in texture_cache,
      'the clear rule still reads graphics_memory_free (that is not the largest free block)')

# The record is keyed on what the cache will allocate: the address and shape that the overlap
# resolution produced (new_info at gpu_addr), not the request as it came in.
check('.address = gpu_addr,' in texture_cache,
      'the failure is not recorded at the address the overlap resolution resolved')
check('.width = new_info.size.width,' in texture_cache,
      'the failure is not recorded with the shape the overlap resolution resolved')
check('request_gpu_addr' not in texture_cache,
      'the failure is still recorded with the incoming request address and shape')
check(texture_cache.count('ShouldSkip(shape)') == 1, 'the skip check is missing or duplicated')

# The allocator does not retry a huge image while the switch is on, and reads the switch once.
check('Eden::HugeImageFailFast::Enabled()' in allocator, 'the allocator does not read the switch')
check('IsHuge(ci.extent.width, ci.extent.height, ci.extent.depth' in allocator,
      'the allocator does not test the image it is allocating')
check('if (!fail_fast)' in allocator, 'the allocator still retries a huge image')

# The session counts print from one path, and only when the switch is on.
check(sources.count('Huge images (session)') == 1,
      'the "Huge images (session)" line is printed from more than one path')
check('Huge images (session)' not in vk_texture_cache,
      'the destructor still prints the session counts (a killed session loses them)')
check('Eden::HugeImageFailFast::Enabled() && frame_tick % 600 == 0' in texture_cache,
      'the session counts are not guarded by EDEN_HUGE_IMAGE_FAIL_FAST')

code = r"""
#include "video_core/huge_image_failures.h"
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
if header.is_file():
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'huge-image-fail-fast'
        compile_and_run = subprocess.run(
            ['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
             '-fsanitize=address,undefined', '-I' + str(root / 'Eglantine/src'), '-x', 'c++', '-',
             '-o', str(exe)], input=code, text=True)
        if compile_and_run.returncode != 0:
            problems.append('the header does not compile on the host')
        elif subprocess.run([str(exe)]).returncode != 0:
            problems.append('the registry behaviour test failed')

if problems:
    print('Huge image fail-fast: FAIL')
    for problem in problems:
        print(' -', problem)
    raise SystemExit(1)
print('Huge image fail-fast: PASS switch off by default, 32 Mi texel rule, shape match, '
      'code-covering clear and skipped count; allocator guard, resolved record/skip and one '
      'guarded session-count line checked')
