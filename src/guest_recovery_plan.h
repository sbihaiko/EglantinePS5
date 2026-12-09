// SPDX-License-Identifier: GPL-3.0-or-later
// ---- What a recovery takes back when the driver runs out of device memory ----
//
// src/guest_memory_service.inc packs cold guest memory, or pages it to the swap store, when a
// driver allocation failed ("EDEN_CRAM_PACK recover"). The pool may already hold part of the ask
// in 2 MiB pieces, and the driver's allocator takes such pieces (tools/patch-radv-pieces.py
// prints its pieces line after a successful allocation), so no one run has to cover the ask.
// EDEN_CRAM_RECOVER_PIECES=1 makes the recovery take the whole ask, in any pieces; without the
// switch only what the pool lacks is taken, as before.
#pragma once

#include <algorithm>
#include <cstddef>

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

} // namespace Eden::GuestMemory
