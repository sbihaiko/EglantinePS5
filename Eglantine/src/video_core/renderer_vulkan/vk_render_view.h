// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "video_core/engines/maxwell_3d.h"
#include "video_core/nx2_render_view.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

namespace Vulkan {

struct DynamicFeatures;

/// The forwarded flags an unlent clear takes from the back's engine before it posts the clear:
/// GPURender raised them on the view, and the packet consumes them. Shaders and ViewportSwizzles
/// stay: the next draw's pipeline lookup (ShaderCache::RefreshStages) and
/// FixedPipelineState::Refresh consume them on the back, and a clear runs neither.
[[nodiscard]] inline Tegra::Engines::Maxwell3D::DirtyState::Flags UnlentClearTaken() {
    static const auto taken = [] {
        auto flags = VideoCommon::Nx2RenderView::Forwarded();
        flags.reset(VideoCommon::Dirty::Shaders);
        flags.reset(Dirty::ViewportSwizzles);
        return flags;
    }();
    return taken;
}

/// EDEN_NX2_RENDER_VIEW_VERIFY: what a draw builds from GPURender's view (nx2_render_view.h)
/// against what it builds from the engine: the pipeline key, render targets, image views,
/// descriptors and dynamic state. The view must be quiet.
void VerifyRenderViewBuild(Tegra::Engines::Maxwell3D& view, Tegra::Engines::Maxwell3D& engine,
                           const DynamicFeatures& features);

} // namespace Vulkan
