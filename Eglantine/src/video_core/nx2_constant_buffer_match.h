// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstring>

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_CB_SAME_PAGE=1 (Lichii b3a4dd6cf4, PR 3190): compares a constant buffer write
/// against the cached device page it lands in. A write of at most 64 bytes compares a word at a
/// time; any other length compares byte for byte. Off, the write goes through the memory manager
/// match, as before.
[[nodiscard]] inline bool Nx2ConstantBufferMatches(const u8* cached, const void* data,
                                                   std::size_t bytes) noexcept {
    if (bytes <= 64 && (bytes & 3) == 0) [[likely]] {
        const auto* const a = reinterpret_cast<const u32*>(cached);
        const auto* const b = static_cast<const u32*>(data);
        for (u32 i = 0, words = static_cast<u32>(bytes >> 2); i < words; ++i) {
            if (a[i] != b[i]) {
                return false;
            }
        }
        return true;
    }
    return std::memcmp(cached, data, bytes) == 0;
}

} // namespace VideoCommon
