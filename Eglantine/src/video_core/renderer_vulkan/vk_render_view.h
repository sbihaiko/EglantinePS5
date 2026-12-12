// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "video_core/engines/maxwell_3d.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_render_view.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

namespace Vulkan {

struct DynamicFeatures;

/// The forwarded flags an unlent clear takes from the back's engine before it posts the clear:
/// GPURender raised them on the view, and the packet consumes them. The next draw's pipeline
/// lookup (ShaderCache::RefreshStages) consumes Shaders on the back, and a clear runs none, so a
/// clear keeps it. EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES=1 also keeps ViewportSwizzles, which
/// FixedPipelineState::Refresh consumes at the next draw; with the switch off the clear takes it,
/// as it did before the switch existed.
[[nodiscard]] inline Tegra::Engines::Maxwell3D::DirtyState::Flags UnlentClearTaken() {
    static const auto taken = [] {
        auto flags = VideoCommon::Nx2RenderView::Forwarded();
        flags.reset(VideoCommon::Dirty::Shaders);
        return flags;
    }();
    static const auto taken_without_swizzles = [] {
        auto flags = taken;
        flags.reset(Dirty::ViewportSwizzles);
        return flags;
    }();
    return VideoCore::PortSwitches::UnlentClearKeepSwizzles() ? taken_without_swizzles : taken;
}

/// EDEN_NX2_RENDER_VIEW_VERIFY: what a draw builds from GPURender's view (nx2_render_view.h)
/// against what it builds from the engine: the pipeline key, render targets, image views,
/// descriptors and dynamic state. The view must be quiet.
void VerifyRenderViewBuild(Tegra::Engines::Maxwell3D& view, Tegra::Engines::Maxwell3D& engine,
                           const DynamicFeatures& features);

} // namespace Vulkan
