// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace VideoCommon {

/// EDEN_NX2_PORT_INLINE_COLLECT=1 (Lichii b3a4dd6cf4, PR 3190): an inline upload on the back opens
/// its arena collector only in the paths that touch the buffer cache; the lock-free path without
/// verification does not. Off, the caller keeps the collector open for the whole upload, as before.
[[nodiscard]] inline bool Nx2InlineCollects(bool inline_collect, bool has_arena, bool lock_free,
                                            bool verify) noexcept {
    return inline_collect && has_arena && (!lock_free || verify);
}

} // namespace VideoCommon
