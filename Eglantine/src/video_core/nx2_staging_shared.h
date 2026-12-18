// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace VideoCommon {

/// EDEN_NX2_PORT_STAGING_UNSHARED=1 (Lichii cc549b0d15, PR 3246): whether a staging buffer pool
/// shares its stream buffer with the render threads. A pool with the arena clock never shares,
/// and a pool without it shares while the render recorders are on. Off, the unshared flag is
/// ignored and the base rule answers, as before.
[[nodiscard]] constexpr bool Nx2StagingPoolShared(bool enabled, bool unshared, bool has_clock,
                                                  bool render_recorders) noexcept {
    return !(enabled && unshared) && !has_clock && render_recorders;
}

} // namespace VideoCommon
