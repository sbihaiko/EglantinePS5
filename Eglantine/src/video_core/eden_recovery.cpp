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
#include "src/guest_recovery_plan.h"
#include "video_core/huge_image_failures.h"

namespace Eden::Recovery {

// The guest memory service gives memory back to the pool (src/guest_memory_service.inc): cold
// guest memory is packed, or goes to the swap store.
extern "C" [[gnu::weak]] std::size_t eden_memory_recover(std::size_t bytes) noexcept;
// Whether the last recovery left the swap store room for more pages (1) or full (0), and the
// store's written bytes this session, raw (src/guest_memory_service.inc).
extern "C" [[gnu::weak]] int eden_memory_recover_store_can_take() noexcept;
extern "C" [[gnu::weak]] unsigned long long eden_swap_written_bytes() noexcept;
// The same with a time limit (EDEN_RECOVER_DEADLINE_MS): `budget_ms` from now the service stops
// waiting for its lock and packs or writes no further slot, and returns what went back so far.
extern "C" [[gnu::weak]] std::size_t eden_memory_recover_for(std::size_t bytes,
                                                             std::uint64_t budget_ms) noexcept;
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

/// The swap store's written bytes this session, or 0 when the service is not there.
std::uint64_t StoreWrittenBytes() noexcept {
    return &eden_swap_written_bytes == nullptr ? 0 : eden_swap_written_bytes();
}

/// Whether the store can still take pages: RecoverMemory's report, false when it is not there.
bool StoreCanTake() noexcept {
    return &eden_memory_recover_store_can_take != nullptr &&
           eden_memory_recover_store_can_take() != 0;
}

/// EDEN_RECOVER_DEADLINE_MS=<ms>: read once; 0 (the default) when the environment does not ask.
/// At most 600,000 (ten minutes): a larger or a negative number would wrap the clock arithmetic.
std::uint64_t RecoverDeadlineMs() noexcept {
    static const std::uint64_t deadline_ms = [] {
        const char* const value = std::getenv("EDEN_RECOVER_DEADLINE_MS");
        if (value == nullptr || value[0] == '\0') {
            return std::uint64_t{0};
        }
        const auto asked = static_cast<std::uint64_t>(std::strtoull(value, nullptr, 10));
        return std::min<std::uint64_t>(asked, std::uint64_t{600'000});
    }();
    return deadline_ms;
}

/// EDEN_RECOVER_FIRST_HEADROOM_MIB=<MiB>: read once; 0 (the default) when the environment does
/// not ask. At most 4096.
std::uint64_t FirstHeadroomBytes() noexcept {
    static const std::uint64_t headroom = [] {
        const char* const value = std::getenv("EDEN_RECOVER_FIRST_HEADROOM_MIB");
        if (value == nullptr || value[0] == '\0') {
            return std::uint64_t{0};
        }
        const auto asked = static_cast<std::uint64_t>(std::strtoull(value, nullptr, 10));
        return std::min<std::uint64_t>(asked, std::uint64_t{4096}) << 20;
    }();
    return headroom;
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
// rule does not apply. The allocation is then tried again for as long as the swap store can take
// more pages or a try wrote more to it (AC4), with the 4 s clock and a hard attempt bound as the
// only endings; each call asks for no less than the allocation's own size.
// The 4 s are read only after the service returns, and one call of it can wait for the service's
// lock and then write slots for longer than that. With EDEN_RECOVER_DEADLINE_MS=<ms> (0, the
// default: as above) that number takes the place of the 4 s and the service gets what is left of
// it with each call (eden_memory_recover_for): it stops waiting for the lock and takes no further
// slot once the time is up. A call that ends early brings less back, so an allocation that a long
// call would have saved can fail with the switch on.
//
// Each try asks for what the allocation needs (16 to 128 MiB) and 16 MiB more, and the service
// gives that back as 2 MiB pieces anywhere in the pool. With EDEN_RECOVER_FIRST_HEADROOM_MIB=<MiB>
// (0, the default: as above) the first try alone asks for the whole need (up to 1 GiB) and that
// many MiB more, in one call: more pieces at once, so a run is more likely among them, at the
// cost of one longer call that takes more of the guest's idle memory and may write more to the
// swap store. The tries after the first are as before.
VkResult Retry(VkResult result, std::uint64_t needed, Site site,
               const std::function<VkResult()>& allocate) noexcept {
    Eden::HugeImageFailFast::retry_calls.fetch_add(1, std::memory_order_relaxed);
    if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        return result;
    }
    const bool pieces = RecoverPieces();
    const auto index = static_cast<unsigned>(site);
    const auto start = std::chrono::steady_clock::now();
    const std::size_t run_before = Eden::GuestMemory::LargestRunBytes();
    // (The store's written bytes at the start, and at the last try: the log reports this retry's
    // total, and the ending rule asks whether the last try advanced it at all.)
    const std::uint64_t written_start = StoreWrittenBytes();
    std::uint64_t written_prev = written_start;
    // (The hard bound of the pieces path: the 4 s clock is the usual ending, this one only makes
    // sure the loop cannot run forever.)
    constexpr unsigned PiecesMaxAttempts = 512;
    // (EDEN_RECOVER_DEADLINE_MS=<ms>: the service gets what is left of the limit with each call,
    // and stops waiting for its lock and taking slots once it is spent.)
    const std::uint64_t deadline_ms =
        &eden_memory_recover_for != nullptr ? RecoverDeadlineMs() : std::uint64_t{0};
    const auto limit = deadline_ms != 0 ? std::chrono::milliseconds(deadline_ms)
                                        : std::chrono::milliseconds(4000);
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
        if (attempt == 0 && FirstHeadroomBytes() != 0) {
            want = std::max(want, std::min<std::uint64_t>(needed, std::uint64_t{1} << 30) +
                                      FirstHeadroomBytes());
        }
        }
        std::size_t back = 0;
        if (deadline_ms != 0) {
            // (At least 1 ms: 0 means no limit to the service.)
            const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
            const std::uint64_t left =
                spent >= 0 && static_cast<std::uint64_t>(spent) < deadline_ms
                    ? deadline_ms - static_cast<std::uint64_t>(spent)
                    : std::uint64_t{1};
            back = eden_memory_recover_for(static_cast<std::size_t>(want), left);
        } else {
            back = eden_memory_recover(static_cast<std::size_t>(want));
        }
        const std::uint64_t written_now = StoreWrittenBytes();
        const bool wrote_more = written_now > written_prev;
        written_prev = written_now;
        result = allocate();
        const std::size_t run_now = Eden::GuestMemory::LargestRunBytes();
        const bool run_covers = run_now != 0 && run_now >= needed;
        const bool out_of_time = std::chrono::steady_clock::now() - start >= limit;
        // (With the switch the run rule does not apply: the driver's allocator takes pieces, so a
        // try is final only at the bound, or once the store can take no more pages and the try
        // wrote nothing more (src/guest_recovery_plan.h, PiecesRetryFinal). Without the switch, as
        // before.)
        const bool last =
            out_of_time ||
            (pieces ? Eden::GuestMemory::PiecesRetryFinal(static_cast<unsigned>(attempt),
                                                          PiecesMaxAttempts, StoreCanTake(), wrote_more)
                    : (back >= want && ++granted == 8) || (run_covers && ++covered == 3));
        // (The tries that gave up have a count of their own: the others must not use up their
        // lines.)
        const bool gave_up_now = last && result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (gave_up_now ? given_up[index].fetch_add(1, std::memory_order_relaxed) < 32
                        : (result == VK_SUCCESS || attempt % 20 == 19) &&
                              logged[index].fetch_add(1, std::memory_order_relaxed) < 64) {
            // (A store that starts over mid-retry takes its count back down: never a wrap.)
            const std::uint64_t wrote = Eden::GuestMemory::WrittenMiB(written_start, written_now);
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
        // (With the switch a shortfall is not the only reason to wait: the store may still be
        // finding pages to take, and the scanner needs a moment between tries.)
        if (back < want || pieces) {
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
