// SPDX-License-Identifier: GPL-3.0-or-later
// ---- The new-handler's one recovery round (headless/main.cpp) ----
//
// A failed allocation asks the guest memory service for memory back. The service packs cold guest
// memory, or pages it to the swap store, and returns what it gave back. A handler that returns
// makes operator new try the allocation again; one round per burst, because a second failure
// within a second means the pool has nothing to give (2026-12-08: an area load left the largest
// free block at 2 MiB and a 10 MiB allocation ended the session).
//
// The round is here, and not inline in the handler, so that the host check
// Eglantine/src/tests/video_core/heap_cap.cpp runs the same bytes the console writes (issue #19,
// AC 3): the service's page-out is PS5 only, so the check passes its own service functions and
// the line is the handler's.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace Eden::HeapRecovery {

// The service's two entry points (src/guest_memory_service.inc): eden_memory_recover, and the
// same with a time limit in ms (0: none), for EDEN_HEAP_RECOVER_MS. Either may be null.
using Recover = std::size_t (*)(std::size_t) noexcept;
using RecoverTimed = std::size_t (*)(std::size_t, std::uint64_t) noexcept;

// Asks the service for the failed allocation's `bytes` plus the pool's headroom, and, when any
// memory came back, writes EDEN_HEAP_RECOVER requested=<bytes> back=<back> and returns it. The
// caller returns from the handler on a non-zero result so that operator new tries again.
// EDEN_HEAP_RECOVER_MS is read each time: getenv does not allocate, and this runs once a burst.
inline std::size_t Round(std::size_t bytes, Recover plain, RecoverTimed timed,
                         const char* limit_ms) noexcept {
    // A time limit of 0 (the default) means none: the request waits for the service.
    const std::uint64_t limit = limit_ms != nullptr && timed != nullptr
                                    ? static_cast<std::uint64_t>(std::strtoull(limit_ms, nullptr, 10))
                                    : std::uint64_t{0};
    const std::size_t ask = bytes + (std::size_t{16} << 20);
    const std::size_t back = limit != 0 ? timed(ask, limit) : plain(ask);
    if (back > 0) {
        std::fprintf(stderr, "EDEN_HEAP_RECOVER requested=%zu back=%zu\n", bytes, back);
    }
    return back;
}

} // namespace Eden::HeapRecovery
