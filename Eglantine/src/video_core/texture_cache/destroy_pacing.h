// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>

#include "common/common_types.h"

namespace VideoCommon {

/// Bytes of sentenced images one frame may destroy: an eighth of the backlog, at least 256 MiB.
[[nodiscard]] constexpr u64 PacedDestroyBudget(u64 backlog_bytes) noexcept {
    return (std::max)(backlog_bytes / 8, u64{256} << 20);
}

/// Whether the sentenced image loop stops before its next image. Under memory pressure it never
/// stops, so the whole backlog goes at once.
[[nodiscard]] constexpr bool StopPacedDestroy(u64 destroyed_bytes, u64 backlog_bytes,
                                              bool under_pressure) noexcept {
    return !under_pressure && destroyed_bytes >= PacedDestroyBudget(backlog_bytes);
}

} // namespace VideoCommon
