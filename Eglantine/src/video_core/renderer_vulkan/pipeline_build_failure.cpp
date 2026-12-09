// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <thread>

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

bool RecoverForPipelineRetry(VkResult result, unsigned attempt) {
#if defined(__PROSPERO__) // PS5
    if (!PipelineBuildRetryable(result, attempt) || &eden_memory_recover == nullptr) {
        return false;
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
