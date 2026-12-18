// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_NOTE_POOLS_FAST=1 (Lichii cc549b0d15, PR 3246): the pool-range slots the
/// back's NotePools keeps between consecutive unlent draws.
inline constexpr size_t Nx2PoolRangeSlots = 4;

/// No slot: the noted range was empty (address 0 or size 0) and was not stored.
inline constexpr u32 Nx2NotePoolNoSlot = ~u32{0};

/// One TIC or TSC pool range a draw reads on GPURender, with the packet that last noted it.
struct Nx2PoolRange {
    GPUVAddr begin{};
    GPUVAddr end{};
    u64 packet{};
};

/// The last TIC and TSC pool ranges GpuSplit::NotePools saw and the slot each occupies.
struct Nx2NotePoolsCache {
    GPUVAddr tic{};
    u64 tic_size{};
    GPUVAddr tsc{};
    u64 tsc_size{};
    u32 tic_slot{Nx2NotePoolNoSlot};
    u32 tsc_slot{Nx2NotePoolNoSlot};
};

/// True when the same TIC and TSC pool ranges are noted again: each range keeps its slot and
/// only its packet changes.
[[nodiscard]] constexpr bool Nx2NotePoolsHit(const Nx2NotePoolsCache& cache, GPUVAddr tic,
                                             u64 tic_size, GPUVAddr tsc, u64 tsc_size) noexcept {
    return tic == cache.tic && tic_size == cache.tic_size && tsc == cache.tsc &&
           tsc_size == cache.tsc_size;
}

/// Stores a noted range in the slot that already holds it, else in the slot with the oldest
/// packet. Returns the slot, or Nx2NotePoolNoSlot when the range is empty and nothing changed.
[[nodiscard]] constexpr u32 Nx2NotePoolRange(std::array<Nx2PoolRange, Nx2PoolRangeSlots>& ranges,
                                             GPUVAddr begin, u64 size, u64 packet) noexcept {
    if (begin == 0 || size == 0) {
        return Nx2NotePoolNoSlot;
    }
    u32 slot = 0;
    for (u32 i = 0; i < Nx2PoolRangeSlots; ++i) {
        const Nx2PoolRange& range = ranges[i];
        if (range.begin == begin && range.end == begin + size) {
            slot = i;
            break;
        }
        if (range.packet < ranges[slot].packet) {
            slot = i;
        }
    }
    ranges[slot] = Nx2PoolRange{begin, begin + size, packet};
    return slot;
}

/// The NotePools fast path: when the cache still describes the same TIC and TSC pool ranges,
/// bump each noted range's slot packet to `packet` and return true with no walk over the pool
/// ranges. Returns false on a miss, leaving the ranges for the slow path.
[[nodiscard]] constexpr bool Nx2NotePoolsFast(std::array<Nx2PoolRange, Nx2PoolRangeSlots>& ranges,
                                              const Nx2NotePoolsCache& cache, GPUVAddr tic,
                                              u64 tic_size, GPUVAddr tsc, u64 tsc_size,
                                              u64 packet) noexcept {
    if (!Nx2NotePoolsHit(cache, tic, tic_size, tsc, tsc_size)) {
        return false;
    }
    if (cache.tic_slot != Nx2NotePoolNoSlot) {
        ranges[cache.tic_slot].packet = packet;
    }
    if (cache.tsc_slot != Nx2NotePoolNoSlot) {
        ranges[cache.tsc_slot].packet = packet;
    }
    return true;
}

} // namespace VideoCommon
