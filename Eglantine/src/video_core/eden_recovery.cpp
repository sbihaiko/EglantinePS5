// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/eden_recovery.h"

#if defined(__PROSPERO__) // PS5

#include <algorithm>
#include <array>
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
// The swap store as numbers: MiB it holds, MiB it may hold, MiB written this session, slots the
// budget and the size refused (src/guest_memory_service.inc; 1 when it is on).
extern "C" [[gnu::weak]] int eden_swap_numbers(unsigned long long numbers[5]) noexcept;
// The pool's largest free run, for the ending rule and the log line (the calls
// src/common/memory_detect.cpp makes).
extern "C" [[gnu::weak]] int32_t sceKernelAvailableDirectMemorySize(int64_t start, int64_t end,
                                                                     size_t alignment,
                                                                     int64_t* found_start,
                                                                     size_t* found_size);
extern "C" [[gnu::weak]] size_t sceKernelGetDirectMemorySize();

namespace {

/// The pool's largest free run in bytes, or 0 when the calls are absent.
std::size_t LargestRunBytes() noexcept {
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
    return largest;
}

/// The store's written MiB for this session, or 0 when the service is not there.
std::uint64_t StoreWrittenMiB() noexcept {
    if (&eden_swap_numbers == nullptr) {
        return 0;
    }
    unsigned long long numbers[5]{};
    return eden_swap_numbers(numbers) == 1 ? numbers[2] : 0;
}

const char* SiteName(Site site) noexcept {
    switch (site) {
    case Site::Image:
        return "image";
    case Site::Buffer:
        return "buffer";
    case Site::Pool:
        return "pool";
    case Site::Other:
    default:
        return "other";
    }
}

// One budget per site: a load's image retries must not use up the lines a descriptor pool needs.
std::array<std::atomic<unsigned>, static_cast<unsigned>(Site::Count)> logged{};
std::array<std::atomic<unsigned>, static_cast<unsigned>(Site::Count)> given_up{};

/// EDEN_CRAM_RECOVER_PIECES=1 (src/guest_memory_service.inc, Eden::GuestMemory::RecoverTarget):
/// the recovery returns the whole ask in 2 MiB pieces, which the driver's allocator takes, so no
/// one run must cover the allocation. Read once; off unless it is 1.
bool RecoverPieces() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_RECOVER_PIECES");
        return value != nullptr && value[0] == '1';
    }();
    return on;
}

} // namespace

// Out of device memory on the console, where the guest, the heap and the driver share one pool:
// the driver asked for memory back once and tried once more, and what came back had gone to
// another taker (a guest write, the heap) by then; the failed allocation ended the session. So
// memory is asked back and the allocation tried again before it counts as failed. The service
// only gives up memory nothing has touched for a while, and finds more of it every second or two,
// so a try that failed waits before the next: 50 ms when nothing came back, 10 ms when less than
// was asked did.
//
// It ends three ways. After 4 s by the clock. After 8 tries that brought all they asked for: an
// allocation that still fails then does not fail for want of memory in the pool, and asking on
// would only empty the guest's. And after 3 tries once the pool's largest free run covers the
// allocation: the memory is there as one run and the allocation still fails, so the run is not
// what it needs (an alignment, a 32-bit window). The run is the rule a piece count misses: the
// service can return 64 MiB in 2 MiB pieces, which is not the 64 MiB run a descriptor pool asks
// for (2026-12-08, Ocarina of Time's first outdoor area).
//
// EDEN_CRAM_RECOVER_PIECES=1 (issue #18) changes the ending: the service returns the whole ask in
// pieces, the driver's allocator takes pieces, so no run must cover the allocation and the run
// rule does not apply. The allocation is then tried at most three times, and each call asks for
// no less than the allocation's own size.
VkResult Retry(VkResult result, std::uint64_t needed, Site site,
               const std::function<VkResult()>& allocate) noexcept {
    Eden::HugeImageFailFast::retry_calls.fetch_add(1, std::memory_order_relaxed);
    if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        return result;
    }
    const bool pieces = RecoverPieces();
    const auto index = static_cast<unsigned>(site);
    const auto start = std::chrono::steady_clock::now();
    const std::size_t run_before = LargestRunBytes();
    const std::uint64_t written_before = StoreWrittenMiB();
    int granted = 0;
    int covered = 0;
    for (int attempt = 0; &eden_memory_recover != nullptr; ++attempt) {
        std::uint64_t want =
            std::clamp<std::uint64_t>(needed, std::uint64_t{16} << 20, std::uint64_t{128} << 20) +
            (std::uint64_t{16} << 20);
        // (The recovery gives back the whole ask now: it must hold all the allocation needs.)
        if (pieces) {
            want = std::max(want, needed);
        }
        const std::size_t back = eden_memory_recover(static_cast<std::size_t>(want));
        result = allocate();
        const std::size_t run_now = LargestRunBytes();
        const bool run_covers = run_now != 0 && run_now >= needed;
        const bool last = std::chrono::steady_clock::now() - start >= std::chrono::seconds(4) ||
                          (pieces ? attempt + 1 >= 3
                                  : (back >= want && ++granted == 8) || (run_covers && ++covered == 3));
        // (The tries that gave up have a count of their own: the others must not use up their
        // lines.)
        const bool gave_up_now = last && result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (gave_up_now ? given_up[index].fetch_add(1, std::memory_order_relaxed) < 32
                        : (result == VK_SUCCESS || attempt % 20 == 19) &&
                              logged[index].fetch_add(1, std::memory_order_relaxed) < 64) {
            // (A store that starts over mid-retry takes its count back down: never a wrap.)
            const std::uint64_t written_now = StoreWrittenMiB();
            const std::uint64_t wrote =
                written_now >= written_before ? written_now - written_before : 0;
            LOG_WARNING(Render_Vulkan,
                        "Out of device memory ({}): needed {} MiB, asked {} MiB back, got {} MiB, "
                        "largest run {} -> {} MiB, store wrote {} MiB, attempt {} {}",
                        SiteName(site), needed >> 20, want >> 20, back >> 20, run_before >> 20,
                        run_now >> 20, wrote, attempt + 1,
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

VkResult Retry(VkResult result, std::uint64_t, Site, const std::function<VkResult()>&) noexcept {
    return result;
}

} // namespace Eden::Recovery

#endif // __PROSPERO__
