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
/// GPURender raised them on the view, and the packet consumes them. Four flags stay on the back
/// because a clear runs none of the work that consumes them:
/// - Shaders: the next draw's pipeline lookup (ShaderCache::RefreshStages).
/// - ViewportSwizzles: FixedPipelineState::Refresh at the next draw.
/// - VertexBuffers: BufferCache::UpdateVertexBuffers at the next draw.
/// - VertexInput: the same pipeline lookup at the next draw.
/// Dropping them left stale vertex buffers, attribute layout and swizzles on the back's next draw,
/// which drew a previous frame's geometry (Ocarina of Time title menu, #199).
/// This change needs no new EDEN_* switch: UnlentClearTaken() is called only from TryUnlendClear,
/// which runs only through GpuSplit::LendsToRender() on the EDEN_NX2_RENDER_FOLLOWER=1 unlent
/// path. It corrects that path and leaves every other renderer path unchanged. The earlier
/// EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES and EDEN_NX2_PORT_VERTEX_DIRTY_KEEP switches stay parsed
/// for config compatibility; the follower path now keeps all four flags with either setting.
[[nodiscard]] inline Tegra::Engines::Maxwell3D::DirtyState::Flags UnlentClearTaken() {
    static const auto taken = [] {
        auto flags = VideoCommon::Nx2RenderView::Forwarded();
        flags.reset(VideoCommon::Dirty::Shaders);
        flags.reset(Dirty::ViewportSwizzles);
        flags.reset(VideoCommon::Dirty::VertexBuffers);
        flags.reset(Dirty::VertexInput);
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
