// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <optional>

#include "common/common_types.h"
#include "video_core/engines/fermi_2d.h"
#include "video_core/surface.h"
#include "video_core/textures/decoders.h"

namespace VideoCore {

/// The bytes a 2D blit writes to its destination, or nothing when the host has no pixel format
/// for the destination.
[[nodiscard]] inline std::optional<u64> Fermi2DDstBytes(
    const Tegra::Engines::Fermi2D::Surface& dst) {
    const auto format = Surface::TryPixelFormatFromRenderTargetFormat(dst.format);
    if (!format) {
        return std::nullopt;
    }
    if (dst.linear == Tegra::Engines::Fermi2D::MemoryLayout::Pitch) {
        return u64{dst.pitch} * dst.height;
    }
    const u32 bpp = Surface::BytesPerBlock(*format);
    return Tegra::Texture::CalculateSize(true, bpp, dst.width, dst.height,
                                         (std::max<u32>)(dst.depth, 1), dst.block_height,
                                         dst.block_depth);
}

} // namespace VideoCore
