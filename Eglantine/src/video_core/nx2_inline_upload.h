// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_INLINE_UPLOAD_SKIP=1 (Lichii cc549b0d15, PR 3246): InlineMemoryFromGuest skips
/// its second upload when SynchronizeBuffer already uploaded the bytes, the range stays in one
/// page and no GPU-modified range covers it.
[[nodiscard]] constexpr bool Nx2InlineUploadAlreadySynced(bool uploaded_nothing, bool single_page,
                                                          bool gpu_modified) noexcept {
    return !uploaded_nothing && single_page && !gpu_modified;
}

} // namespace VideoCommon
