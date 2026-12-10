// SPDX-License-Identifier: GPL-3.0-or-later
// ---- The swap's second hash of a unit, and when a lookup may skip the read of store.bin (issue #9) ----
//
// A slot that the swap verified this session keeps a second hash in RAM. Its first hash is the
// store's Ps5Hash, which index.bin holds. A unit that matches the slot on both hashes is equal to it,
// so the lookup makes no compare read. The second hash is never written to disk. This header is pure:
// it makes no console call, reads no guest's memory and touches no swap store, so
// tools/test_swap_verify.py compiles it on the host and runs it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace Eden::SwapVerify {

// A unit's second hash. It is a different function from Ps5Hash (FNV-1a over 64-bit words, with a
// rotation after each word), so one wrong function does not match the other.
inline std::uint64_t SecondHash(const std::uint8_t* bytes, std::size_t size) noexcept {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (std::size_t at = 0; at + 8 <= size; at += 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes + at, 8);
        hash = (hash ^ word) * 0x100000001B3ull;
        hash = (hash << 31) | (hash >> 33);
    }
    return hash;
}

// True when a unit whose first hash matches a slot is equal to it with no read of the store. The
// slot must be verified this session: a slot that is not verified always takes the compare read.
inline bool SameWithoutRead(bool slot_verified, std::uint64_t slot_second, std::uint64_t unit_second) noexcept {
    return slot_verified && slot_second == unit_second;
}

}  // namespace Eden::SwapVerify
