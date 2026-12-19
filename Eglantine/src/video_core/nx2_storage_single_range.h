// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"
#include "core/device_memory_manager.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_SSBO_SINGLE_RANGE=1 (Lichii cc549b0d15, PR 3246): true when a storage binding
/// clamped by a native or table pointer starts in the same 4 KiB page as its aligned start. The
/// binding then lies inside one contiguous device range, so the multi-range query finds one
/// segment.
[[nodiscard]] constexpr bool Nx2StorageBindingKnownSingle(bool native_pointer, bool table_pointer,
                                                          GPUVAddr gpu_addr,
                                                          GPUVAddr aligned_gpu_addr) noexcept {
    return (native_pointer || table_pointer) &&
           (gpu_addr >> Core::DEVICE_PAGEBITS) ==
               (aligned_gpu_addr >> Core::DEVICE_PAGEBITS);
}

/// EDEN_NX2_PORT_SSBO_SINGLE_RANGE=1: whether ResolveMultiRangeStorage returns without a
/// virtual-range query. The caller gates on PortSwitches::SsboSingleRange() with a short-circuit
/// &&, so with the switch off this helper does not run. Verification always runs the query.
[[nodiscard]] constexpr bool Nx2StorageBindingSkipsMultiRange(bool known_single_range,
                                                              bool verify) noexcept {
    return known_single_range && !verify;
}

} // namespace VideoCommon
