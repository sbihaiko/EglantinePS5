// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
#include <string>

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
    // EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES is off by default: arm it the way a user does, through
    // the environment and the central switch read, and restore both afterwards.
    const char* const prev_env = std::getenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
    const std::optional<std::string> prev_env_value =
        prev_env != nullptr ? std::optional<std::string>{prev_env} : std::nullopt;
    setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::UnlentClearKeepSwizzles());
    SCOPE_EXIT {
        if (prev_env_value) {
            setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", prev_env_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
        }
        VideoCore::PortSwitches::ReadSwitch();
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

    // With the switch off the clear takes ViewportSwizzles too, as it did before the switch
    // existed: the switch-off path keeps the base behaviour.
    setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::UnlentClearKeepSwizzles());
    Flags base_engine;
    base_engine.set(Vulkan::Dirty::ViewportSwizzles);
    base_engine.set(VideoCommon::Dirty::Shaders);
    base_engine &= ~Vulkan::UnlentClearTaken();
    CHECK_FALSE(base_engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(base_engine.test(VideoCommon::Dirty::Shaders));
}
