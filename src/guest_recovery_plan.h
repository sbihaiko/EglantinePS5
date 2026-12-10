// SPDX-License-Identifier: GPL-3.0-or-later
// ---- What a recovery takes back when the driver runs out of device memory ----
//
// src/guest_memory_service.inc packs cold guest memory, or pages it to the swap store, when a
// driver allocation failed ("EDEN_CRAM_PACK recover"). The pool may already hold part of the ask
// in 2 MiB pieces, and the driver's allocator takes such pieces (tools/patch-radv-pieces.py
// prints its pieces line after a successful allocation), so no one run has to cover the ask.
// EDEN_CRAM_RECOVER_PIECES=1 makes the recovery take the whole ask, in any pieces; without the
// switch only what the pool lacks is taken, as before.
//
// The same header holds the one reading of the pool's largest free run and the one arithmetic of
// the store's written bytes, so that the recover line (src/guest_memory_service.inc) and the retry
// (Eglantine/src/video_core/eden_recovery.cpp) measure one source.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#if defined(PS5_NATIVE) || defined(__PROSPERO__)
extern "C" {
[[gnu::weak]] std::int64_t sceKernelGetDirectMemorySize();
[[gnu::weak]] std::int32_t sceKernelAvailableDirectMemorySize(std::int64_t, std::int64_t,
                                                              std::size_t, std::int64_t*,
                                                              std::size_t*);
}
#endif

namespace Eden::GuestMemory {

// The smallest ask the recovery takes (src/guest_memory_service.inc, LargeRequest): takers come in
// between two calls.
inline constexpr std::size_t LargeRequest = std::size_t{64} << 20;

// The bytes the recovery takes back. With `pieces` it is the whole ask: the driver's allocator
// takes 2 MiB pieces, so the pieces the recovery returns add up to it and no one run must cover
// the allocation. Without it, only what the pool does not already hold is taken, and never less
// than LargeRequest.
inline std::size_t RecoverTarget(std::size_t asked, std::size_t pool_free, bool pieces) noexcept {
    if (pieces) {
        return asked;
    }
    if (asked > LargeRequest && pool_free != 0 && pool_free < asked) {
        return std::max(asked - pool_free, LargeRequest);
    }
    return asked;
}

// The pool's largest free run in bytes, or 0 when the calls are absent or fail. RecoverMemory and
// the retry both call it, so run_before_mib/run_after_mib and the retry's run_before/run_now
// measure the same source.
inline std::size_t LargestRunBytes() noexcept {
#if defined(PS5_NATIVE) || defined(__PROSPERO__)
    if (&sceKernelAvailableDirectMemorySize == nullptr || &sceKernelGetDirectMemorySize == nullptr) {
        return 0;
    }
    const std::int64_t total = sceKernelGetDirectMemorySize();
    if (total <= 0) {
        return 0;
    }
    std::int64_t start = 0;
    std::size_t largest = 0;
    // A slot of the sparse tables (src/memory_pages.cpp, SparseSlot): 2 MiB.
    constexpr std::size_t alignment = std::size_t{2} << 20;
    return sceKernelAvailableDirectMemorySize(0, total, alignment, &start, &largest) == 0 ? largest
                                                                                          : 0;
#else
    return 0;
#endif
}

// The bytes the swap store wrote between two readings of its counter. A store that started over
// mid-call took its count back down: never a negative delta.
inline std::uint64_t WrittenBytes(std::uint64_t before, std::uint64_t now) noexcept {
    return now >= before ? now - before : 0;
}

// The MiB of those bytes: the recover line's wrote_mib, and the retry's "store wrote".
inline std::uint64_t WrittenMiB(std::uint64_t before, std::uint64_t now) noexcept {
    return WrittenBytes(before, now) >> 20;
}

// The retry's ending rule with EDEN_CRAM_RECOVER_PIECES=1 (Eglantine/src/video_core/eden_recovery.cpp,
// Retry): it always tries three times, then stops at the hard attempt bound, or once the store can
// take no more pages and the try wrote nothing more. While the store has room, or a try advanced
// the store's counter, a failed allocation is tried again (AC4).
inline bool PiecesRetryFinal(unsigned attempt, unsigned max_attempts, bool store_can_take,
                             bool wrote_more) noexcept {
    return attempt + 1 >= max_attempts ||
           (attempt + 1 >= 3 && !store_can_take && !wrote_more);
}

} // namespace Eden::GuestMemory
