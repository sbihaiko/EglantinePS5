// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_BACK_IDLE_BATCH=1 (Lichii b3a4dd6cf4, PR 3190): the back checks for an idle hook
/// request every 16 entries of a batch and once after it, and every 32 spin iterations while it
/// waits for the front. Off, the back checks after every entry and every spin, as before.
[[nodiscard]] inline bool Nx2BackIdleHookCheckDue(bool idle_batch, u32 batch_entries) noexcept {
    return !idle_batch || (batch_entries & 15) == 0;
}

[[nodiscard]] inline bool Nx2BackIdleHookCheckWhileSpinning(bool idle_batch, u32 spins) noexcept {
    return !idle_batch || (spins & 31) == 0;
}

[[nodiscard]] inline bool Nx2BackRunsIdleHookAfterBatch(bool idle_batch, bool requested,
                                                         bool has_hook) noexcept {
    return idle_batch && requested && has_hook;
}

} // namespace VideoCommon
