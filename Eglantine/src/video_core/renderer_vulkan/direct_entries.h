// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

#include "common/common_types.h"

namespace Vulkan {

/// The fixed half.entries capacity of EDEN_NX2_PORT_DIRECT_ENTRIES
/// (vk_graphics_pipeline.cpp).
inline constexpr u32 DirectEntryCapacity = 24;

/// Whether a captured descriptor update list fits the direct half. The rasterizer asserts this
/// before it resizes the direct array, because the array is fixed storage in the capture.
[[nodiscard]] constexpr bool DirectEntriesFit(size_t entry_count) noexcept {
    return entry_count <= DirectEntryCapacity;
}

} // namespace Vulkan
