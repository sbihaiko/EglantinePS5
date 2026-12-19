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

    // The switch is accepted for config compatibility; with it off the follower path still
    // leaves ViewportSwizzles on the back (#199).
    setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::UnlentClearKeepSwizzles());
    Flags base_engine;
    base_engine.set(Vulkan::Dirty::ViewportSwizzles);
    base_engine.set(VideoCommon::Dirty::Shaders);
    base_engine &= ~Vulkan::UnlentClearTaken();
    CHECK(base_engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(base_engine.test(VideoCommon::Dirty::Shaders));
}

// The packet raised VertexBuffers and VertexInput on the view, and GPURender consumes them
// there. The back's next draw consumes both: BufferCache::UpdateVertexBuffers reads
// VertexBuffers, and the pipeline lookup reads VertexInput. A clear runs none of them, so the
// clear must leave the two flags on the back's engine for the follower path (#199).
TEST_CASE("An unlent clear leaves the vertex dirty flags on the back with the switch off or on",
          "[video_core][nx2_render_view]") {
    using Flags = Tegra::Engines::Maxwell3D::DirtyState::Flags;
    // Both switches are off by default: arm them the way a user does, through the environment
    // and the central switch read, and restore both afterwards.
    const char* const prev_vertex_env = std::getenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
    const std::optional<std::string> prev_vertex_value =
        prev_vertex_env != nullptr ? std::optional<std::string>{prev_vertex_env} : std::nullopt;
    const char* const prev_swizzles_env = std::getenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
    const std::optional<std::string> prev_swizzles_value =
        prev_swizzles_env != nullptr ? std::optional<std::string>{prev_swizzles_env} : std::nullopt;
    SCOPE_EXIT {
        if (prev_vertex_value) {
            setenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP", prev_vertex_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
        }
        if (prev_swizzles_value) {
            setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", prev_swizzles_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    // The switch is accepted for config compatibility; with it off the follower path still
    // leaves both vertex flags on the back (#199).
    unsetenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
    setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::VertexDirtyKeep());
    Flags base_engine;
    base_engine.set(VideoCommon::Dirty::VertexBuffers);
    base_engine.set(Vulkan::Dirty::VertexInput);
    base_engine.set(VideoCommon::Dirty::Shaders);
    base_engine &= ~Vulkan::UnlentClearTaken();
    CHECK(base_engine.test(VideoCommon::Dirty::VertexBuffers));
    CHECK(base_engine.test(Vulkan::Dirty::VertexInput));
    CHECK(base_engine.test(VideoCommon::Dirty::Shaders));

    // With the switch on the clear leaves both flags for the back's next draw.
    setenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::VertexDirtyKeep());
    Flags engine;
    engine.set(Vulkan::Dirty::Blending);
    engine.set(VideoCommon::Dirty::VertexBuffers);
    engine.set(Vulkan::Dirty::VertexInput);
    engine.set(VideoCommon::Dirty::Shaders);
    engine &= ~Vulkan::UnlentClearTaken();
    // The packet consumes a flag a draw rebuilds from the clear's own state.
    CHECK_FALSE(engine.test(Vulkan::Dirty::Blending));
    // The back's next draw consumes these, so the clear must not drop them.
    CHECK(engine.test(VideoCommon::Dirty::VertexBuffers));
    CHECK(engine.test(Vulkan::Dirty::VertexInput));
    CHECK(engine.test(VideoCommon::Dirty::Shaders));

    // With both keep switches on the clear leaves the viewport swizzles as well.
    setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::UnlentClearKeepSwizzles());
    Flags both_engine;
    both_engine.set(Vulkan::Dirty::ViewportSwizzles);
    both_engine.set(VideoCommon::Dirty::VertexBuffers);
    both_engine.set(Vulkan::Dirty::VertexInput);
    both_engine &= ~Vulkan::UnlentClearTaken();
    CHECK(both_engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(both_engine.test(VideoCommon::Dirty::VertexBuffers));
    CHECK(both_engine.test(Vulkan::Dirty::VertexInput));
}

// #199: with EDEN_NX2_RENDER_FOLLOWER=1 and no keep switch set, an unlent clear dropped
// VertexBuffers, VertexInput and ViewportSwizzles from the back's engine, so the next draw after
// the clear reused the previous draw's vertex buffers, attribute layout and swizzles, and the
// Ocarina of Time title menu drew a stale stretched entry beside the current ones. The follower
// path must keep these flags on the back by default.
TEST_CASE("An unlent clear keeps the vertex and swizzle dirty flags on the back by default",
          "[video_core][nx2_render_view]") {
    using Flags = Tegra::Engines::Maxwell3D::DirtyState::Flags;
    const char* const prev_vertex_env = std::getenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
    const std::optional<std::string> prev_vertex_value =
        prev_vertex_env != nullptr ? std::optional<std::string>{prev_vertex_env} : std::nullopt;
    const char* const prev_swizzles_env = std::getenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
    const std::optional<std::string> prev_swizzles_value =
        prev_swizzles_env != nullptr ? std::optional<std::string>{prev_swizzles_env} : std::nullopt;
    SCOPE_EXIT {
        if (prev_vertex_value) {
            setenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP", prev_vertex_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
        }
        if (prev_swizzles_value) {
            setenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES", prev_swizzles_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    // Default follower configuration: neither keep switch is set.
    unsetenv("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP");
    unsetenv("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::VertexDirtyKeep());
    REQUIRE_FALSE(VideoCore::PortSwitches::UnlentClearKeepSwizzles());

    Flags engine;
    engine.set(Vulkan::Dirty::Blending);
    engine.set(Vulkan::Dirty::ViewportSwizzles);
    engine.set(VideoCommon::Dirty::VertexBuffers);
    engine.set(Vulkan::Dirty::VertexInput);
    engine.set(VideoCommon::Dirty::Shaders);
    engine.set(VideoCommon::Dirty::NullEntry);

    engine &= ~Vulkan::UnlentClearTaken();

    // The packet consumes a flag a draw rebuilds from the clear's own state.
    CHECK_FALSE(engine.test(Vulkan::Dirty::Blending));
    // The back's next draw consumes these, so the clear must not drop them.
    CHECK(engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(engine.test(VideoCommon::Dirty::VertexBuffers));
    CHECK(engine.test(Vulkan::Dirty::VertexInput));
    CHECK(engine.test(VideoCommon::Dirty::Shaders));
    // The view's "no flag" slot is not a forwarded flag the clear takes.
    CHECK(engine.test(VideoCommon::Dirty::NullEntry));
}
