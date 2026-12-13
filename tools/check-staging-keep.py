#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the staging pool's keep cap (EDEN_STAGING_KEEP_MIB) and its age rule
(EDEN_STAGING_KEEP_FRAMES) on the host.

The check compiles the pool's own text with stubs for Vulkan and the scheduler: the two switch
readers, FreeDeferred, ReleaseCompleted, TickFrame, GetStagingBuffer, TryGetReservedBuffer,
ReleaseCache and ReleaseLevel of vk_staging_buffer_pool.cpp, the StagingBuffer entry of its header,
and the real StagingBufferEntries and Eden::StagingBuffers helpers. Only CreateStagingBuffer is a
stub here; the check reads the real one's text for the last-use stamp.

The game of the fixture asks for two 16 MiB uploads a frame while the GPU is one frame behind, so
two sets of buffers take turns. It also leaves 14 MiB of small uploads unused, holds one 8 MiB
download deferred from frame 3 to frame 5, and asks once for a 48 MiB upload. The binary runs once
per set of switches:

  - no cap: the pool makes 12 buffers and keeps the small ones.
  - cap 32, no age: every frame from the third lets go of a buffer the next frame makes again, and
    the log line is the one from before the age rule, byte for byte. An age of 0 or one that is
    not a number is the same run.
  - cap 32, age 1: the same loss, because each buffer goes one whole frame unused.
  - cap 32, age 2: the pool makes 12 buffers and none after frame 3 but the 48 MiB one; the small
    unused ones go; the deferred download counts from its return; a buffer over 32 MiB and a
    short pool do not look at the age. The three cap lines are compared word for word.
  - cap 32, age 100000: the age in effect is 600, and nothing goes in a run of 40 frames.
  - age 4, no cap: one line says the age does nothing.

The fixture is a model, not the console: it shows what the rule does, not what the game gains.
"""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
from eglantine_source import EGLANTINE, source as eglantine_source  # the core, part of this repository

root = Path(__file__).resolve().parents[1]
cache = Path((root / '.local/headless-cache').read_text().strip())
# unordered_map.h includes boost; the build fetches it into the CPM cache, and CI installs no
# system copy. The fixture's plain c++ call needs the same include path the build uses.
boost_includes = ['-I' + str(p) for p in (cache / 'source/.cache/cpm/boost').glob('*/libs/*/include')]
assert boost_includes, f'Boost headers not found under {cache}/source/.cache/cpm/boost'
pool = 'src/video_core/renderer_vulkan/vk_staging_buffer_pool'
cpp = eglantine_source(pool + '.cpp')
header = eglantine_source(pool + '.h')


def between(text, first, last, reverse=False):
    start = text.index(first)
    return text[start:text.rindex(last) if reverse else text.index(last, start)]


switches = between(cpp, 'constexpr u64 STAGING_KEEP_OFF', '\nsize_t GetStreamBufferSize(')
frame_end = between(cpp, 'void StagingBufferPool::FreeDeferred(', '\ntemplate <typename F>')
lookup = between(cpp, 'StagingBufferRef StagingBufferPool::GetStagingBuffer(',
                 '\nStagingBufferRef StagingBufferPool::CreateStagingBuffer(')
sweeps = between(cpp, 'void StagingBufferPool::ReleaseCache(', '\n} // namespace Vulkan', reverse=True)
ref = between(header, 'struct StagingBufferRef {', '\nclass StagingBufferPool {')
entry = between(header, '    struct StagingBuffer {', '    static constexpr size_t NUM_LEVELS')

# The stub below stands in for CreateStagingBuffer: the real one has to stamp the entry it makes.
create = between(cpp, 'StagingBufferRef StagingBufferPool::CreateStagingBuffer(',
                 '\nStagingBufferPool::StagingBuffersCache& StagingBufferPool::GetCache(')
if not re.search(r'\.tick = Now\(\),\s*\.last_use_frame = frame_count,\s*\};', create):
    sys.exit('Staging keep: CreateStagingBuffer does not stamp the new entry with frame_count')

code = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "common/bit_util.h"
#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_entries.h"
#include "staging_buffers.h"

#define ASSERT(condition) assert(condition)

namespace Eden::Performance {
inline bool short_pool = false;
inline bool GraphicsMemoryIsShort() { return short_pool; }
} // namespace Eden::Performance

using ::Eden::StagingBuffers::IdleLongEnough;
static_assert(IdleLongEnough(5, 5, 0) && IdleLongEnough(5, 0, 0)); // no age rule
static_assert(!IdleLongEnough(5, 5, 1)); // used in the frame that ends
static_assert(IdleLongEnough(5, 4, 1) && !IdleLongEnough(5, 4, 2) && IdleLongEnough(5, 3, 2));
static_assert(!IdleLongEnough(5, 6, 1)); // a stamp past the frame is no age
static_assert(!IdleLongEnough(600, 1, 600) && IdleLongEnough(601, 1, 600));

using VkBuffer = int;
using VkDeviceAddress = u64;
using VkDeviceSize = u64;
namespace vk {
struct Buffer {
    int handle = 0;
    int operator*() const noexcept { return handle; }
};
} // namespace vk

namespace Vulkan {
enum class MemoryUsage { DeviceLocal, Upload, Download, Stream };
namespace {
''' + switches + r'''
} // namespace
''' + ref + r'''
struct StagingBufferPool {
''' + entry + r'''
    static constexpr size_t NUM_LEVELS = sizeof(size_t) * CHAR_BIT;
    using StagingBuffers = StagingBufferEntries<StagingBuffer>;
    using StagingBuffersCache = std::array<StagingBuffers, NUM_LEVELS>;

    struct Lock {
        ~Lock() {}
    };
    Lock LockSharedPool() { return {}; }
    u64 Now() const noexcept { return now; }
    bool IsFree(u64 tick) const noexcept { return tick <= completed; }
    StagingBuffersCache& GetCache(MemoryUsage usage) {
        return usage == MemoryUsage::DeviceLocal ? device_local_cache
               : usage == MemoryUsage::Upload    ? upload_cache
                                                 : download_cache;
    }

    void FreeDeferred(StagingBufferRef& ref) noexcept;
    void ReleaseCompleted();
    void TickFrame();
    StagingBufferRef GetStagingBuffer(size_t size, MemoryUsage usage, bool deferred = false);
    std::optional<StagingBufferRef> TryGetReservedBuffer(size_t size, MemoryUsage usage,
                                                         bool deferred);
    StagingBufferRef CreateStagingBuffer(size_t size, MemoryUsage usage, bool deferred);
    void ReleaseCache(MemoryUsage usage);
    void ReleaseLevel(StagingBuffersCache& cache, size_t log2);

    u64 now = 1;       // the tick the commands recorded now go in
    u64 completed = 0; // the last tick the GPU is done with
    size_t made = 0;

    StagingBuffersCache device_local_cache;
    StagingBuffersCache upload_cache;
    StagingBuffersCache download_cache;
    size_t current_delete_level = 0;
    u64 frame_count = 0;
    u64 keep_frames_seen = 0;
    u64 keep_total_bytes = 0;
    u64 keep_frames_released = 0;
    u64 keep_frames_kept = 0;
    u64 unique_ids{};
};

''' + frame_end + lookup + r'''
// The stub: an entry made as the pool makes it, with no Vulkan buffer behind it.
StagingBufferRef StagingBufferPool::CreateStagingBuffer(size_t size, MemoryUsage usage,
                                                        bool deferred) {
    const u32 log2_size = Common::Log2Ceil<u32>(u32(size));
    const bool exact = ::Eden::StagingBuffers::Exact(size, usage != MemoryUsage::DeviceLocal);
    StagingBuffer entry{
        .buffer = {},
        .device_address = 0,
        .mapped_span = {},
        .size = ::Eden::StagingBuffers::Size(size, log2_size, exact),
        .usage = usage,
        .log2_level = log2_size,
        .index = unique_ids++,
        .tick = Now(),
        .last_use_frame = frame_count,
        .retired = false,
    };
    ++made;
    const StagingBufferRef ref = entry.Ref();
    StagingBuffers& cache_level = GetCache(usage)[log2_size];
    if (deferred) {
        cache_level.deferred.emplace(entry.index, std::move(entry));
    } else {
        cache_level.entries.push_back(std::move(entry));
    }
    return ref;
}

''' + sweeps + r'''
} // namespace Vulkan

namespace {
using Vulkan::MemoryUsage;
constexpr size_t MiB = size_t{1} << 20;
constexpr u64 Frames = 40;

size_t Kept(Vulkan::StagingBufferPool::StagingBuffersCache& cache) {
    size_t count = 0;
    for (const auto& level : cache) {
        count += level.entries.size();
    }
    return count;
}
} // namespace

// mode: "off" (no cap), "cap" (the cap lets go of what the next frame needs) or "age" (the age
// rule keeps it). The switches themselves come from the environment, read by the pool's code.
int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    assert(mode == "off" || mode == "cap" || mode == "age" || mode == "two");
    if (mode == "two") {
        // The buffer arena (EDEN_NX2_BUFFER_ARENA) has two pools. Each keeps its own frame
        // counters, so each names its own first, second ... frame that let buffers go; a run of
        // two pools writes one "1 frames" line per pool.
        Vulkan::StagingBufferPool a, b;
        for (int frame = 0; frame < 4; ++frame) {
            for (Vulkan::StagingBufferPool* p : {&a, &b}) {
                p->now = 2 * frame + 1;
                p->completed = 2 * frame;
                p->GetStagingBuffer(4 * MiB, MemoryUsage::Upload);
                p->completed = 2 * frame + 1;
                p->TickFrame();
            }
        }
        return 0;
    }
    Vulkan::StagingBufferPool pool;
    Vulkan::StagingBufferRef held{};
    for (u64 frame = 0; frame < Frames; ++frame) {
        // The frame's commands go in tick frame + 1. While the frame asks for its buffers the
        // GPU still works on the frame before; it is done with that one when the frame ends.
        pool.now = frame + 1;
        pool.completed = frame == 0 ? 0 : frame - 1;
        const size_t made_before = pool.made;
        if (frame == 0) {
            for (const size_t size : {4 * MiB, 4 * MiB, 2 * MiB, 2 * MiB, MiB, MiB}) {
                pool.GetStagingBuffer(size, MemoryUsage::Upload); // never used again
            }
        }
        pool.GetStagingBuffer(16 * MiB, MemoryUsage::Upload);
        pool.GetStagingBuffer(16 * MiB, MemoryUsage::Upload);
        if (frame == 3) {
            held = pool.GetStagingBuffer(8 * MiB, MemoryUsage::Download, true);
        }
        if (frame == 5) {
            pool.FreeDeferred(held);
        }
        if (frame == 10) {
            pool.GetStagingBuffer(48 * MiB, MemoryUsage::Upload);
        }
        const size_t made_now = pool.made - made_before;
        pool.completed = frame;
        pool.TickFrame();

        const size_t downloads = Kept(pool.download_cache);
        const size_t over_32 = pool.upload_cache[26].entries.size();
        // A buffer over 32 MiB goes at the first frame end that finds it idle, at any age.
        assert(over_32 == (frame == 10 ? 1u : 0u));
        if (mode == "cap") {
            // The cap took a 16 MiB buffer at the end of every frame from the second, so the
            // frame after it had to make one again.
            assert(frame < 2 || made_now >= 1);
        } else {
            // 6 small ones, two sets of two, then the download and the 48 MiB one.
            assert(made_now == (frame == 0 ? 8u : frame == 1 ? 2u : frame == 3 || frame == 10 ? 1u : 0u));
        }
        if (mode == "age") {
            // Handed out in frame 3, back in frame 5: with an age of 2 it stays at the ends of
            // frames 5 and 6 and goes at the end of frame 7. Counted from frame 3 it would go
            // at the end of frame 6.
            assert(downloads == (frame == 5 || frame == 6 ? 1u : 0u));
            // The six small unused uploads go at the end of frame 2; the two sets stay.
            assert(Kept(pool.upload_cache) == (frame == 0 ? 8u : frame == 1 ? 10u : 4u) + over_32);
        }
        if (mode == "off") {
            // No cap: the small ones stay (two idle uploads a level), and the download stays
            // until the sweep of its level (the 23rd call).
            assert(Kept(pool.upload_cache) == (frame == 0 ? 8u : 10u) + over_32);
            assert(downloads == (frame >= 5 && frame < 22 ? 1u : 0u));
        }
    }
    assert(mode == "cap" ? pool.made > Frames : pool.made == 12);

    // A short pool lets go of every idle buffer, whatever the last frames used.
    ::Eden::Performance::short_pool = true;
    pool.completed = Frames + 1;
    pool.TickFrame();
    assert(Kept(pool.upload_cache) == 0 && Kept(pool.download_cache) == 0);
    for (const auto& level : pool.upload_cache) {
        assert(level.iterate_index == 0 && level.delete_index == 0);
    }
}
'''

KEEP = r'EDEN_STAGING_KEEP cap=32MiB released=\d+ buffers \d+KiB this frame \(\d+ frames, \d+MiB so far\)'
AGE = r' age=\d+frames kept=\d+ buffers \d+KiB \(released in \d+ frames, kept in \d+\)'


def run(executable, mode, switches):
    env = {name: value for name, value in os.environ.items() if not name.startswith('EDEN_STAGING_KEEP')}
    env.update(switches)
    done = subprocess.run([str(executable), mode], env=env, capture_output=True, text=True, timeout=30)
    if done.returncode != 0:
        sys.exit(f'Staging keep: {mode} {switches} failed\n{done.stdout}{done.stderr}')
    return done.stderr.splitlines()


def expect(condition, message, lines):
    if not condition:
        sys.exit('Staging keep: ' + message + '\n' + '\n'.join(lines))


with tempfile.TemporaryDirectory(prefix='eglantine-staging-keep-') as directory:
    source_path = Path(directory) / 'check.cpp'
    executable = Path(directory) / 'check'
    source_path.write_text(code)
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-I' + str(root / 'headless'),
                    '-I' + str(EGLANTINE / 'src'), *boost_includes,
                    str(source_path), '-o', str(executable)], check=True)

    lines = run(executable, 'off', {})
    expect(lines == [], 'no switch, yet the pool wrote a line', lines)
    lines = run(executable, 'off', {'EDEN_STAGING_KEEP_FRAMES': '4'})
    expect(lines == ['EDEN_STAGING_KEEP_FRAMES=4 (no effect: EDEN_STAGING_KEEP_MIB is off)'],
           'the age with no cap must say once that it does nothing', lines)

    before = run(executable, 'cap', {'EDEN_STAGING_KEEP_MIB': '32'})
    expect(before and all(re.fullmatch(KEEP, line) for line in before),
           'the cap with no age must write the line from before the age rule', before)
    for off in ('0', 'frames', ''):
        lines = run(executable, 'cap', {'EDEN_STAGING_KEEP_MIB': '32', 'EDEN_STAGING_KEEP_FRAMES': off})
        expect(lines == before, f'an age of {off!r} must be the cap with no age', lines)

    lines = run(executable, 'cap', {'EDEN_STAGING_KEEP_MIB': '32', 'EDEN_STAGING_KEEP_FRAMES': '1'})
    expect(lines[:1] == ['EDEN_STAGING_KEEP_FRAMES=1'] and len(lines) > 1 and
           all(re.fullmatch(KEEP + AGE, line) for line in lines[1:]) and
           all(' age=1frames ' in line for line in lines[1:]),
           'an age of 1 must be named once and on every cap line', lines)

    lines = run(executable, 'age', {'EDEN_STAGING_KEEP_MIB': '32', 'EDEN_STAGING_KEEP_FRAMES': '2'})
    expect(lines == [
        'EDEN_STAGING_KEEP_FRAMES=2',
        # Frame 1: 46 MiB idle, all of it used in frame 0.
        'EDEN_STAGING_KEEP cap=32MiB released=0 buffers 0KiB this frame (1 frames, 0MiB so far)'
        ' age=2frames kept=8 buffers 47104KiB (released in 0 frames, kept in 1)',
        # Frame 2: the six small ones went two frames unused; the set of frame 1 stays.
        'EDEN_STAGING_KEEP cap=32MiB released=6 buffers 14336KiB this frame (2 frames, 14MiB so far)'
        ' age=2frames kept=2 buffers 32768KiB (released in 1 frames, kept in 2)',
        # Frame 7, the 4th one over the cap: the download, two frames after its return.
        'EDEN_STAGING_KEEP cap=32MiB released=1 buffers 8192KiB this frame (4 frames, 22MiB so far)'
        ' age=2frames kept=2 buffers 32768KiB (released in 2 frames, kept in 4)',
    ], 'an age of 2 must keep the two sets and report what it kept', lines)

    # Nothing is 600 frames old in a run of 40: the cap lets nothing go, as with no cap.
    lines = run(executable, 'off', {'EDEN_STAGING_KEEP_MIB': '32', 'EDEN_STAGING_KEEP_FRAMES': '100000'})
    expect(lines[:1] == ['EDEN_STAGING_KEEP_FRAMES=600'] and len(lines) > 1 and
           all(' released=0 buffers 0KiB ' in line and ' age=600frames ' in line for line in lines[1:]),
           'the age stops at 600 frames', lines)

    # The two pools of the buffer arena keep their own counters: a run of two pools writes one
    # "1 frames" line per pool. Shared counters would put the second pool's first tick at 2.
    lines = run(executable, 'two', {'EDEN_STAGING_KEEP_MIB': '0'})
    first = [line for line in lines if '(1 frames,' in line]
    expect(len(first) == 2, 'two pools do not each start their own frame count', lines)
print('Staging keep: PASS the cap with no age is unchanged; an age keeps what the last frames used, '
      'counts a deferred buffer from its return, and yields to the over-32-MiB sweep and to a short pool')
