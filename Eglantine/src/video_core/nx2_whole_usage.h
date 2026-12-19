// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_WHOLE_USAGE=1 (Lichii cc549b0d15, PR 3246): a buffer uploaded within this many
/// stamps keeps the fine per-range usage tracker; a later or never-uploaded buffer is tracked as
/// a whole buffer.
inline constexpr u64 Nx2WholeUsageFineWindow = 64;

/// True when the buffer takes the whole-buffer path: it was never uploaded, or its last upload
/// is older than the fine window.
[[nodiscard]] constexpr bool Nx2WholeUsageUsesWhole(u64 last_upload_tick, u64 now) noexcept {
    return last_upload_tick == 0 || now - last_upload_tick > Nx2WholeUsageFineWindow;
}

/// True when the usage stamp can be reused without touching the tracker: the last usage tick is
/// still unmapped, and the previous tick is absent, also unmapped, or still waits on the cached
/// GPU completed tick.
[[nodiscard]] constexpr bool Nx2WholeUsageFastHit(u64 last_usage_tick, u64 mapped,
                                                  u64 prev_usage_tick,
                                                  u64 prev_not_free_gpu_tick,
                                                  u64 gpu_tick) noexcept {
    return last_usage_tick > mapped &&
           (prev_usage_tick == 0 || prev_usage_tick > mapped ||
            prev_not_free_gpu_tick == gpu_tick);
}

/// True when `offset` and `size` repeat one of the two last tracked ranges, so the tracker
/// already covers the range.
[[nodiscard]] constexpr bool Nx2WholeUsageSeenRange(u64 offset, u64 size, u64 last0_offset,
                                                    u64 last0_size, u64 last1_offset,
                                                    u64 last1_size) noexcept {
    return (offset == last0_offset && size == last0_size) ||
           (offset == last1_offset && size == last1_size);
}

} // namespace VideoCommon
