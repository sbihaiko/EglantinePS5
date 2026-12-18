// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_ARENA_TICK64=1 (Lichii cc549b0d15, PR 3246): the buffer arena's fast clock
/// cache snapshot. Its key buckets stamps by 16 by default, as PR 3217 left them, and by 64 with
/// the switch on. The snapshot holds the mapped cursor and the known GPU completed tick read
/// together on the cache miss, so a hit needs no atomic load on the clock or the scheduler.
class ArenaFastCache {
public:
    /// The bucket of `now`: 16 stamps wide off, 64 stamps wide on.
    [[nodiscard]] static constexpr u64 Key(u64 now, bool tick64) noexcept {
        return now >> (tick64 ? 6 : 4);
    }

    [[nodiscard]] bool Fresh(u64 now, bool tick64) const noexcept {
        return Key(now, tick64) == clock_stamp;
    }

    void Refresh(u64 now, bool tick64, u64 mapped_cursor, u64 known_gpu_tick) noexcept {
        clock_stamp = Key(now, tick64);
        mapped = mapped_cursor;
        gpu_tick = known_gpu_tick;
    }

    [[nodiscard]] u64 Mapped() const noexcept {
        return mapped;
    }

    /// EDEN_NX2_PORT_ARENA_TICK64 (#38): the cached GPU completed tick (valid after a refresh).
    [[nodiscard]] u64 GpuTick() const noexcept {
        return gpu_tick;
    }

private:
    u64 clock_stamp{};
    u64 mapped{};
    u64 gpu_tick{};
};

} // namespace VideoCommon
