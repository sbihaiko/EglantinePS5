// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>

#include "common/logging.h"
#include "common/memory_detect.h"
#include "video_core/renderer_vulkan/pipeline_build_failure.h"

#if defined(__PROSPERO__) // PS5
// The guest memory service gives memory back to the pool (src/guest_memory_service.inc), as for
// a failed device memory allocation (vulkan_memory_allocator.cpp).
extern "C" [[gnu::weak]] std::size_t eden_memory_recover(std::size_t bytes) noexcept;
// The same with a time limit in ms (0: none), for EDEN_PIPELINE_RECOVER_MS.
extern "C" [[gnu::weak]] std::size_t eden_memory_recover_for(std::size_t bytes,
                                                             std::uint64_t budget_ms) noexcept;
#endif // PS5

namespace Vulkan {

#if defined(__PROSPERO__) // PS5
namespace {

/// EDEN_PIPELINE_FAIL_MEMO=1 (pipeline_build_failure.h), read once.
bool FailMemoOn() {
    static const bool on = [] {
        const char* const value = std::getenv("EDEN_PIPELINE_FAIL_MEMO");
        const bool enabled = value != nullptr && value[0] == '1';
        if (enabled) {
            std::fprintf(stderr,
                         "EDEN_PIPELINE_FAIL_MEMO=1: a graphics pipeline build that fails twice "
                         "with %llu MiB or more free in one block asks for no memory and its key "
                         "is not built again (%zu keys at most)\n",
                         static_cast<unsigned long long>(PipelineFailRoomBytes >> 20),
                         PipelineFailMemoKeys);
        }
        return enabled;
    }();
    return on;
}

/// The keys whose build gave up. Never destroyed: a build worker may run after static destructors.
struct FailMemo {
    std::mutex mutex;
    std::unordered_set<std::uint64_t> keys;
    unsigned gave_up_lines{}; ///< stderr lines written about builds that gave up
    unsigned skipped_lines{}; ///< stderr lines written about builds that did not run
    unsigned short_lines{};   ///< stderr lines written about failures with the pool short
};

/// The stderr lines of each kind written at most.
constexpr unsigned MaxFailMemoLines = 32;

FailMemo& Memo() {
    static FailMemo* const memo = new FailMemo;
    return *memo;
}

/// Remembers `key_hash` while the memo has room for it, and writes a stderr line. When the key is
/// newly remembered the build stops for the session, and one LOG line names the decision and the
/// reason (#16): the stage flags, whether a vertex shader module was there, and the guard's line.
void RememberFailedPipeline(std::uint64_t key_hash, VkResult result, std::uint64_t room,
                            VkShaderStageFlags stage_flags, bool vertex_module) {
    FailMemo& memo = Memo();
    bool remembered = false;
    bool contained = false;
    bool line = false;
    std::size_t held = 0;
    {
        std::scoped_lock lock{memo.mutex};
        if (memo.keys.size() < PipelineFailMemoKeys) {
            remembered = memo.keys.insert(key_hash).second;
        }
        contained = memo.keys.contains(key_hash);
        held = memo.keys.size();
        line = memo.gave_up_lines < MaxFailMemoLines;
        if (line) {
            ++memo.gave_up_lines;
        }
    }
    if (remembered) {
        LOG_ERROR(Render_Vulkan,
                  "Graphics pipeline {:016x}: Eden drops it for this session. Its create info had "
                  "stage flags {:#x} and {} vertex shader module. The driver failed {} tries with "
                  "{} MiB free in one block, so the failure is not for want of memory: the "
                  "driver's guard names the cause (\"vertex stage without a shader\", "
                  "binaries[MESA_SHADER_VERTEX] is null). The pipeline's draws are dropped.",
                  key_hash, stage_flags, vertex_module ? "a" : "no", PipelineFailTriesWithRoom,
                  static_cast<unsigned long long>(room >> 20));
    }
    if (!line) {
        return;
    }
    std::fprintf(stderr,
                 "EDEN_PIPELINE_FAIL_MEMO pipeline=%016llx result=%d failed %u times with %llu "
                 "MiB free in one block: no memory asked back, %s (%zu remembered)\n",
                 static_cast<unsigned long long>(key_hash), static_cast<int>(result),
                 PipelineFailTriesWithRoom, static_cast<unsigned long long>(room >> 20),
                 contained ? "not built again" : "not remembered, the memo is full", held);
}

/// Writes a stderr line for a failure that asks for memory as before: the room it found says
/// whether PipelineFailRoomBytes fits the console.
void NoteFailureWithoutRoom(std::uint64_t key_hash, VkResult result, std::optional<u64> room) {
    FailMemo& memo = Memo();
    std::scoped_lock lock{memo.mutex};
    if (memo.short_lines >= MaxFailMemoLines) {
        return;
    }
    ++memo.short_lines;
    std::fprintf(stderr,
                 "EDEN_PIPELINE_FAIL_MEMO pipeline=%016llx result=%d failed with %lld MiB free in "
                 "one block (-1: not read), under %llu: memory asked back as before\n",
                 static_cast<unsigned long long>(key_hash), static_cast<int>(result),
                 room ? static_cast<long long>(*room >> 20) : -1LL,
                 static_cast<unsigned long long>(PipelineFailRoomBytes >> 20));
}

} // Anonymous namespace
#endif // PS5

bool PipelineBuildKnownToFail(std::uint64_t key_hash) {
#if defined(__PROSPERO__) // PS5
    if (!FailMemoOn()) {
        return false;
    }
    FailMemo& memo = Memo();
    std::scoped_lock lock{memo.mutex};
    if (!memo.keys.contains(key_hash)) {
        return false;
    }
    if (memo.skipped_lines < MaxFailMemoLines) {
        ++memo.skipped_lines;
        std::fprintf(stderr,
                     "EDEN_PIPELINE_FAIL_MEMO pipeline=%016llx: its build gave up before, the "
                     "driver is not called\n",
                     static_cast<unsigned long long>(key_hash));
    }
    return true;
#else // PS5
    static_cast<void>(key_hash);
    return false;
#endif // PS5
}

bool RecoverForPipelineRetry(VkResult result, unsigned attempt, std::uint64_t key_hash,
                             unsigned& tries_with_room, VkShaderStageFlags stage_flags,
                             bool vertex_module) {
#if defined(__PROSPERO__) // PS5
    if (!PipelineBuildRetryable(result, attempt) || &eden_memory_recover == nullptr) {
        return false;
    }
    if (FailMemoOn()) {
        // The pool's largest free block (memory_detect.cpp), read after the failure.
        const std::optional<u64> room = Common::GetProcessCommitRoom();
        const PipelineFailAction action =
            PipelineFailActionFor(room.has_value(), room.value_or(0), tries_with_room);
        if (action == PipelineFailAction::BuildAgain) {
            ++tries_with_room;
            return true;
        }
        if (action == PipelineFailAction::GiveUp) {
            RememberFailedPipeline(key_hash, result, room.value_or(0), stage_flags, vertex_module);
            return false;
        }
        NoteFailureWithoutRoom(key_hash, result, room);
    }
    constexpr std::size_t want = std::size_t{64} << 20;
    // EDEN_PIPELINE_RECOVER_MS=<ms> (0, the default: no limit), read once: the request stops
    // waiting for the service's lock and takes no further slot after that time. A request that
    // is cut brings less back; the build is tried again all the same, after its wait.
    static const std::uint64_t limit_ms = [] {
        const char* const value = std::getenv("EDEN_PIPELINE_RECOVER_MS");
        return value != nullptr && &eden_memory_recover_for != nullptr
                   ? static_cast<std::uint64_t>(std::strtoull(value, nullptr, 10))
                   : std::uint64_t{0};
    }();
    const std::size_t back =
        limit_ms != 0 ? eden_memory_recover_for(want, limit_ms) : eden_memory_recover(want);
    // The service finds more cold memory every second or two: the waits of one build span more
    // than that (PipelineBuildRetryWindowMs), so that a later try meets memory an early one did not.
    const unsigned wait_ms = back < want ? PipelineBuildRetryWaitMs(attempt) : 0;
    LOG_WARNING(Render_Vulkan,
                "Pipeline build failed for want of memory ({}): asked {} MiB back, got {} MiB, "
                "building again after {} ms (retry {} of {})",
                static_cast<int>(result), want >> 20, back >> 20, wait_ms, attempt + 1,
                PipelineBuildRetries);
    if (wait_ms != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    }
    return true;
#else // PS5
    static_cast<void>(result);
    static_cast<void>(attempt);
    static_cast<void>(key_hash);
    static_cast<void>(tries_with_room);
    static_cast<void>(stage_flags);
    static_cast<void>(vertex_module);
    return false;
#endif // PS5
}

void ReportPipelineBuildFailure(VkResult result) {
    static std::atomic_flag reported;
    if (result != VK_ERROR_OUT_OF_HOST_MEMORY || reported.test_and_set()) {
        return;
    }
#ifdef _WIN32
    // The system-wide commit and limit (GetPerformanceInfo). GlobalMemoryStatusEx would give the
    // process's own limit instead when that is lower, which the page file doesn't change.
    const Common::ProcessMemoryUsage usage = Common::GetProcessMemoryUsage();
    if (usage.system_commit_limit != 0) {
        constexpr double GiB = 1024.0 * 1024.0 * 1024.0;
        LOG_CRITICAL(Render_Vulkan,
                     "The GPU driver ran out of host memory building a pipeline: Windows commit is "
                     "{:.1f} of {:.1f} GiB. The commit limit is RAM plus the page file, and a "
                     "Switch 2 game commits 14 GiB of guest memory when it starts. If commit is "
                     "near the limit, enlarge the page file. Pipelines that fail draw nothing.",
                     static_cast<double>(usage.system_commit) / GiB,
                     static_cast<double>(usage.system_commit_limit) / GiB);
        return;
    }
#endif
    LOG_CRITICAL(Render_Vulkan,
                 "The GPU driver ran out of host memory building a pipeline. Close other programs "
                 "or add swap; until then, pipelines that fail draw nothing.");
}

} // namespace Vulkan
