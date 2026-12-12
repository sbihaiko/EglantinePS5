// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/dirty_flags.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/renderer_vulkan/vk_render_view.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

// An unlent clear takes from the back's engine the forwarded flags GPURender raised on the view.
// FixedPipelineState::Refresh and the next draw's pipeline lookup consume two of them on the
// back, and a clear runs neither, so the clear must leave them for that draw.
TEST_CASE("An unlent clear leaves the viewport swizzles and the shaders on the back's engine",
          "[video_core][nx2_render_view]") {
    using Flags = Tegra::Engines::Maxwell3D::DirtyState::Flags;
    // EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES is off by default: the test turns on the kept set.
    const bool prev_keep = VideoCore::PortSwitches::g_unlent_clear_keep_swizzles.exchange(
        true, std::memory_order_relaxed);
    SCOPE_EXIT {
        VideoCore::PortSwitches::g_unlent_clear_keep_swizzles.store(prev_keep,
                                                                    std::memory_order_relaxed);
    };
    Flags engine;
    engine.set(Vulkan::Dirty::Blending);
    engine.set(Vulkan::Dirty::ViewportSwizzles);
    engine.set(VideoCommon::Dirty::Shaders);
    engine.set(VideoCommon::Dirty::NullEntry);

    engine &= ~Vulkan::UnlentClearTaken();

    // The packet consumes a flag a draw rebuilds from the clear's own state.
    CHECK_FALSE(engine.test(Vulkan::Dirty::Blending));
    // The back's next draw consumes these, so the clear must not drop them.
    CHECK(engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(engine.test(VideoCommon::Dirty::Shaders));
    // The view's "no flag" slot is not a forwarded flag the clear takes.
    CHECK(engine.test(VideoCommon::Dirty::NullEntry));
}
