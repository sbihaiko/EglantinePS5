#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host check of EDEN_PIPELINE_FAIL_MEMO (Eglantine/src/video_core/renderer_vulkan/
pipeline_build_failure.cpp): the file is compiled as the console compiles it (__PROSPERO__) and as
a host does, against a pool and a guest memory service made here.

It checks that the switch unset leaves RecoverForPipelineRetry as it was (memory asked back at
every retry, whatever the pool holds), that the switch on asks for nothing when the pool has room,
builds once more and then gives up and remembers the key, that a short pool or one that cannot be
read is asked for memory as before and remembers nothing, that the memo is bounded, and that a
host build never remembers.

Not tested here, and nowhere without a console: the driver's failure itself, the build loop of
GraphicsPipeline that calls these functions, and what the pool's largest free block reads there.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / 'Eglantine/src/video_core/renderer_vulkan/pipeline_build_failure.cpp'
compiler = os.environ.get('CXX', 'c++')

VULKAN = r'''
#pragma once
#include <cstdint>
typedef enum VkResult {
    VK_SUCCESS = 0,
    VK_ERROR_OUT_OF_HOST_MEMORY = -1,
    VK_ERROR_OUT_OF_DEVICE_MEMORY = -2,
    VK_ERROR_INITIALIZATION_FAILED = -3,
    VK_ERROR_DEVICE_LOST = -4,
} VkResult;
typedef std::uint32_t VkShaderStageFlags;
enum : std::uint32_t {
    VK_SHADER_STAGE_VERTEX_BIT = 0x1,
    VK_SHADER_STAGE_FRAGMENT_BIT = 0x10,
    VK_SHADER_STAGE_TASK_BIT_EXT = 0x40,
    VK_SHADER_STAGE_MESH_BIT_EXT = 0x80,
};
'''
LOGGING = r'''
#pragma once
#include <string>
#include <vector>
inline std::vector<std::string>& CheckLogLines() {
    static std::vector<std::string> lines;
    return lines;
}
template <typename... Args>
void CheckLog(const char* format, const Args&...) { CheckLogLines().emplace_back(format); }
#define LOG_WARNING(category, ...) CheckLog(__VA_ARGS__)
#define LOG_ERROR(category, ...) CheckLog(__VA_ARGS__)
#define LOG_CRITICAL(category, ...) CheckLog(__VA_ARGS__)
'''
HARNESS = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include "common/logging.h"
#include "common/memory_detect.h"
#include "video_core/renderer_vulkan/pipeline_build_failure.h"

namespace {
std::optional<u64> pool_room;
unsigned recover_calls = 0;
constexpr std::uint64_t MiB = std::uint64_t{1} << 20;
} // namespace

// The pool's largest free block, as memory_detect.cpp reads it on the console.
std::optional<u64> Common::GetProcessCommitRoom() {
    return pool_room;
}
// The guest memory service: all that was asked comes back, so no retry waits.
extern "C" std::size_t eden_memory_recover(std::size_t bytes) noexcept {
    ++recover_calls;
    return bytes;
}
extern "C" std::size_t eden_memory_recover_for(std::size_t bytes, std::uint64_t) noexcept {
    ++recover_calls;
    return bytes;
}

using Vulkan::PipelineBuildKnownToFail;
using Vulkan::PipelineBuildRetries;
using Vulkan::RecoverForPipelineRetry;

/// The switch's drop decision, as the console writes it: one LOG line per key that names the
/// decision, the RADV guard's own line and the absent vertex binary.
static bool DropLineNamed() {
    for (const std::string& line : CheckLogLines())
        if (line.find("vertex stage without a shader") != std::string::npos &&
            line.find("binaries[MESA_SHADER_VERTEX]") != std::string::npos)
            return true;
    return false;
}

/// One build that fails with `result` at every try: the tries it ran, as GraphicsPipeline's loop.
static unsigned FailingBuild(VkResult result, std::uint64_t key) {
    unsigned tries_with_room = 0;
    for (unsigned attempt = 0;; ++attempt) {
        if (!RecoverForPipelineRetry(result, attempt, key, tries_with_room)) {
            return attempt + 1;
        }
    }
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const bool console = std::strcmp(argv[1], "host") != 0;
    const bool memo = console && std::strcmp(argv[1], "on") == 0;
    assert(memo == (console && std::getenv("EDEN_PIPELINE_FAIL_MEMO") != nullptr));
    if (!console) {
        // A host has no guest memory service: every failure stands at once, nothing is remembered.
        pool_room = 9420 * MiB;
        assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, 1) == 1);
        assert(recover_calls == 0 && !PipelineBuildKnownToFail(1));
        assert(!DropLineNamed());
        return 0;
    }
    assert(!PipelineBuildKnownToFail(1));

    // The pool has 9.4 GiB free in one block, the boot of 2026-12-08.
    pool_room = 9420 * MiB;
    if (!memo) {
        // Unset: one try and four retries, memory asked back before each retry.
        assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, 1) == PipelineBuildRetries + 1);
        assert(recover_calls == PipelineBuildRetries);
        assert(!PipelineBuildKnownToFail(1));
        recover_calls = 0;
        pool_room.reset();
        assert(FailingBuild(VK_ERROR_OUT_OF_HOST_MEMORY, 2) == PipelineBuildRetries + 1);
        assert(recover_calls == PipelineBuildRetries && !PipelineBuildKnownToFail(2));
        assert(!DropLineNamed());
        return 0;
    }
    // On: two tries, no memory asked back, the key remembered and no other.
    assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, 1) == 2);
    assert(recover_calls == 0);
    assert(PipelineBuildKnownToFail(1) && !PipelineBuildKnownToFail(2));

    // Exactly the room of the rule counts as room; one byte less does not.
    pool_room = Vulkan::PipelineFailRoomBytes;
    assert(FailingBuild(VK_ERROR_OUT_OF_HOST_MEMORY, 2) == 2);
    assert(recover_calls == 0 && PipelineBuildKnownToFail(2));

    // A short pool: as without the switch, and the key is not remembered.
    pool_room = Vulkan::PipelineFailRoomBytes - 1;
    assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, 3) == PipelineBuildRetries + 1);
    assert(recover_calls == PipelineBuildRetries && !PipelineBuildKnownToFail(3));

    // A pool that cannot be read: the same.
    recover_calls = 0;
    pool_room.reset();
    assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, 4) == PipelineBuildRetries + 1);
    assert(recover_calls == PipelineBuildRetries && !PipelineBuildKnownToFail(4));

    // Short at the first failure, room at the next two: one request, then the build gives up.
    recover_calls = 0;
    {
        unsigned tries_with_room = 0;
        pool_room = 2 * MiB;
        assert(RecoverForPipelineRetry(VK_ERROR_OUT_OF_DEVICE_MEMORY, 0, 5, tries_with_room));
        assert(recover_calls == 1 && tries_with_room == 0);
        pool_room = 512 * MiB;
        assert(RecoverForPipelineRetry(VK_ERROR_OUT_OF_DEVICE_MEMORY, 1, 5, tries_with_room));
        assert(recover_calls == 1 && tries_with_room == 1 && !PipelineBuildKnownToFail(5));
        assert(!RecoverForPipelineRetry(VK_ERROR_OUT_OF_DEVICE_MEMORY, 2, 5, tries_with_room));
        assert(recover_calls == 1 && PipelineBuildKnownToFail(5));
    }

    // A failure that is not for want of memory stands at once, and is not remembered.
    recover_calls = 0;
    pool_room = 9420 * MiB;
    assert(FailingBuild(VK_ERROR_INITIALIZATION_FAILED, 6) == 1);
    assert(recover_calls == 0 && !PipelineBuildKnownToFail(6));

    // The memo is bounded: the keys past its size give up as the others do, unremembered.
    const std::uint64_t base = 1000;
    for (std::uint64_t key = base; key < base + Vulkan::PipelineFailMemoKeys + 8; ++key) {
        assert(FailingBuild(VK_ERROR_OUT_OF_DEVICE_MEMORY, key) == 2);
    }
    assert(recover_calls == 0);
    assert(PipelineBuildKnownToFail(base));
    assert(!PipelineBuildKnownToFail(base + Vulkan::PipelineFailMemoKeys + 7));
    assert(PipelineBuildKnownToFail(1) && PipelineBuildKnownToFail(2));
    assert(PipelineBuildKnownToFail(5));
    // The drop is Eden's decision with its reason: one LOG line names it, and the RADV guard's
    // line and the absent vertex binary are in it.
    assert(DropLineNamed());
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='eglantine-pipeline-fail-memo-') as directory:
    folder = Path(directory)
    (folder / 'vulkan').mkdir()
    (folder / 'vulkan/vulkan_core.h').write_text(VULKAN)
    (folder / 'common').mkdir()
    (folder / 'common/logging.h').write_text(LOGGING)
    (folder / 'check.cpp').write_text(HARNESS)
    flags = [compiler, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
             '-I' + str(folder), '-I' + str(root / 'Eglantine/src'), str(source),
             str(folder / 'check.cpp')]
    subprocess.run(flags + ['-D__PROSPERO__', '-o', str(folder / 'console')], check=True)
    subprocess.run(flags + ['-o', str(folder / 'host')], check=True)
    environment = {name: value for name, value in os.environ.items()
                   if name != 'EDEN_PIPELINE_FAIL_MEMO'}
    lines = {}
    for mode, binary, switch in (('off', 'console', None), ('on', 'console', '1'),
                                 ('host', 'host', '1')):
        env = dict(environment)
        if mode != 'off':
            env['EDEN_PIPELINE_FAIL_MEMO'] = switch
        done = subprocess.run([str(folder / binary), mode], env=env, timeout=60,
                              stderr=subprocess.PIPE, text=True)
        if done.returncode != 0:
            raise SystemExit(f'Pipeline fail memo: {mode} failed\n{done.stdout}{done.stderr}')
        lines[mode] = done.stderr.splitlines()

assert lines['off'] == [], 'the switch unset wrote to stderr'
assert lines['host'] == [], 'a host build wrote to stderr'
named = [line for line in lines['on'] if line.startswith('EDEN_PIPELINE_FAIL_MEMO=1')]
assert len(named) == 1, 'the switch on does not name itself once'
assert len(lines['on']) <= 1 + 3 * 32, 'the stderr lines are not bounded'
assert any('pipeline=0000000000000003 result=-2' in line and 'memory asked back as before' in line
           for line in lines['on']), 'no line for a failure that found the pool short'
assert any('pipeline=0000000000000004' in line and 'with -1 MiB' in line
           for line in lines['on']), 'no line for a failure that could not read the pool'
assert any('pipeline=0000000000000001 result=-2' in line and 'not built again' in line
           for line in lines['on']), 'no line for the first key that gave up'
print('Pipeline fail memo: PASS unset as before, room ends the retries and is remembered, '
      'a short or unread pool recovers as before, bounded memo and lines, host unchanged')
