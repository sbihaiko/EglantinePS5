// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"

namespace VideoCommon {

/// EDEN_NX2_PORT_STAGES_CLEAN=1 (Lichii cc549b0d15, PR 3246): the state ShaderCache keeps for
/// whether the last valid RefreshStages still describes the shader stages.
struct Nx2StagesCleanState {
    bool shader_dirty{};
    bool last_shaders_valid{};
    u64 removal_serial{};
    u64 seen_removal_serial{};
    const void* gpu_memory{};
    const void* seen_gpu_memory{};
};

/// True when no shader register, mapping, or removal changed since the last valid
/// RefreshStages.
[[nodiscard]] constexpr bool Nx2StagesClean(const Nx2StagesCleanState& state) noexcept {
    return !state.shader_dirty && state.last_shaders_valid &&
           state.removal_serial == state.seen_removal_serial &&
           state.gpu_memory == state.seen_gpu_memory;
}

/// EDEN_NX2_PORT_STAGES_CLEAN=1: whether CurrentGraphicsPipeline keeps its current pipeline
/// without refreshing the stages. The caller gates on PortSwitches::StagesClean() with a
/// short-circuit &&, so with the switch off this helper and its state reads do not run. With the
/// switch on, the lookup key must be unchanged, a pipeline current, no vertex input lent, the
/// stages clean, and the draw not a native mesh draw.
[[nodiscard]] constexpr bool Nx2KeepCurrentGraphicsPipeline(bool key_unchanged, bool has_pipeline,
                                                            bool vertex_input_lent,
                                                            bool stages_clean,
                                                            bool mesh_draw) noexcept {
    return key_unchanged && has_pipeline && !vertex_input_lent && stages_clean && !mesh_draw;
}

} // namespace VideoCommon
