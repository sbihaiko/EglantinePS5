// SPDX-License-Identifier: GPL-3.0-or-later
// Which last-resort reclaim of Own slots a recovery call may make (src/guest_memory_service.inc,
// RecoverMemory; issue #197).
#pragma once
#include <cstddef>

namespace Eden::GuestMemory::FaultReclaim {
// The cold limit in seconds this call uses for Own slots and Clean slots, or 0 for none.
// idle_mode: EDEN_CRAM_IDLE (Idle slots are in use).
// cut: the call is past its deadline (EDEN_RECOVER_DEADLINE_MS).
// freed, given, bytes: what this call has freed or been given so far, and what it was asked for.
// driver, wait: what the call is. A waiting request (both true) is a failed allocation's retry and
// keeps EDEN_SWAP_LAST_RESORT_OWN_S (request_cold_s). A fault handler's wait for a block
// (WaitForBlock: both false) takes EDEN_SWAP_FAULT_LAST_RESORT_OWN_S (fault_cold_s). Any other
// call (the heap's try, the keeper) takes nothing.
// Each of the two switches keeps its own call: one never changes the other's result.
constexpr std::size_t OwnColdSeconds(bool idle_mode, bool cut, std::size_t freed, std::size_t given,
                                     std::size_t bytes, bool driver, bool wait,
                                     std::size_t request_cold_s, std::size_t fault_cold_s) noexcept {
    if (!idle_mode || cut || freed + given >= bytes) return 0;
    if (driver && wait) return request_cold_s;
    if (!driver && !wait) return fault_cold_s;
    return 0;
}
} // namespace Eden::GuestMemory::FaultReclaim
