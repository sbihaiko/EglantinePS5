// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/eden_recovery.h"

#if defined(__PROSPERO__) // PS5

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <thread>

#include "common/logging.h"
#include "video_core/huge_image_failures.h"

namespace Eden::Recovery {

// The guest memory service gives memory back to the pool (src/guest_memory_service.inc): cold
// guest memory is packed, or goes to the swap store.
extern "C" [[gnu::weak]] std::size_t eden_memory_recover(std::size_t bytes) noexcept;
// The pool's largest free run, for the log line: what an allocation that needs one long run asks
// for, and what the recovery left (src/common/memory_detect.cpp asks the same two calls).
extern "C" [[gnu::weak]] int32_t sceKernelAvailableDirectMemorySize(int64_t start, int64_t end,
                                                                     size_t alignment,
                                                                     int64_t* found_start,
                                                                     size_t* found_size);
extern "C" [[gnu::weak]] size_t sceKernelGetDirectMemorySize();

namespace {
/// The pool's largest free run in MiB, or 0 when the calls are absent.
std::size_t LargestRunMiB() noexcept {
    if (&sceKernelAvailableDirectMemorySize == nullptr || &sceKernelGetDirectMemorySize == nullptr) {
        return 0;
    }
    const std::size_t total = sceKernelGetDirectMemorySize();
    int64_t start = 0;
    std::size_t largest = 0;
    if (total == 0 ||
        sceKernelAvailableDirectMemorySize(0, static_cast<int64_t>(total), std::size_t{2} << 20,
                                           &start, &largest) != 0) {
        return 0;
    }
    return largest >> 20;
}
} // namespace

// Out of device memory on the console, where the guest, the heap and the driver share one pool:
// the driver asked for memory back once and tried once more, and what came back had gone to
// another taker (a guest write, the heap) by then; the failed allocation ended the session. So
// memory is asked back and the allocation tried again before it counts as failed. The service
// only gives up memory nothing has touched for a while, and finds more of it every second or two,
// so a try that failed waits before the next: 50 ms when nothing came back, 10 ms when less than
// was asked did.
// For 4 s by the clock, then the allocation fails as before. It used to be 40 tries, which waited
// only when nothing came back: 41 minutes into a Mario Kart World session each request brought
// 2 MiB (what the try before it had left behind), 32 tries were gone in 20 ms and the rest in
// 0.4 s, the render target they were for went without memory and the session ended; the images
// before it at the same load had theirs after up to 18 tries.
// And for 8 requests that brought all they asked for: an allocation that still fails then does not
// fail for want of memory in the pool, and asking on would only empty the guest's.
VkResult Retry(VkResult result, std::uint64_t bytes,
               const std::function<VkResult()>& allocate) noexcept {
    Eden::HugeImageFailFast::retry_calls.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<unsigned> logged{};
    static std::atomic<unsigned> given_up{};
    const auto start = std::chrono::steady_clock::now();
    const std::size_t run_before = LargestRunMiB();
    int granted = 0;
    for (int attempt = 0;
         result == VK_ERROR_OUT_OF_DEVICE_MEMORY && &eden_memory_recover != nullptr; ++attempt) {
        const std::uint64_t want =
            std::clamp<std::uint64_t>(bytes, std::uint64_t{16} << 20, std::uint64_t{128} << 20) +
            (std::uint64_t{16} << 20);
        const std::size_t back = eden_memory_recover(static_cast<std::size_t>(want));
        result = allocate();
        const bool last = std::chrono::steady_clock::now() - start >= std::chrono::seconds(4) ||
                          (back >= want && ++granted == 8);
        // (The tries that gave up have a count of their own: the others must not use up their
        // lines.)
        const bool gave_up_now = last && result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (gave_up_now ? given_up.fetch_add(1, std::memory_order_relaxed) < 32
                        : (result == VK_SUCCESS || attempt % 20 == 19) &&
                              logged.fetch_add(1, std::memory_order_relaxed) < 64) {
            LOG_WARNING(Render_Vulkan,
                        "Out of device memory: asked {} MiB back, got {} MiB, largest run {} -> {} MiB, "
                        "attempt {} {}",
                        want >> 20, back >> 20, run_before, LargestRunMiB(), attempt + 1,
                        result == VK_SUCCESS ? "succeeded"
                                             : gave_up_now ? "failed, the last one" : "failed");
        }
        if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY || last) {
            break;
        }
        if (back < want) {
            std::this_thread::sleep_for(std::chrono::milliseconds(back == 0 ? 50 : 10));
        }
    }
    return result;
}

} // namespace Eden::Recovery

#else

namespace Eden::Recovery {

VkResult Retry(VkResult result, std::uint64_t, const std::function<VkResult()>&) noexcept {
    return result;
}

} // namespace Eden::Recovery

#endif // __PROSPERO__
