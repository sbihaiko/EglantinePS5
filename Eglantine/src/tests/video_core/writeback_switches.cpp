// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/texture_cache/writeback_switches.h"
#include "video_core/texture_cache/recreated_images.h"

TEST_CASE("Overlap write-backs stay on only for the tested titles",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::WritebackSwitches;
    using Settings::RendererBackend;
    for (const RendererBackend backend :
         {RendererBackend::Vulkan, RendererBackend::OpenGL_GLSL, RendererBackend::OpenGL_GLASM,
          RendererBackend::OpenGL_SPIRV}) {
        REQUIRE(WritebackDefault(DuskbloodsNetworkTestProgramId, backend));
        REQUIRE(WritebackDefault(KirbyForgottenLandNs2eProgramId, backend));
        REQUIRE_FALSE(WritebackDefault(0, backend));
        REQUIRE_FALSE(WritebackDefault(0x01004D300C5AE000ULL, backend));
        // Ocarina of Time: write-backs regress Castle Town (#2038), and #818's stale-upload skip
        // is its frame rate.
        REQUIRE_FALSE(WritebackDefault(0x0400486024DEC000ULL, backend));
    }
    // Fortune's Weave: Vulkan only, stale-page uploads included.
    REQUIRE(WritebackDefault(FireEmblemFortunesWeaveProgramId, RendererBackend::Vulkan));
    REQUIRE_FALSE(WritebackDefault(FireEmblemFortunesWeaveProgramId, RendererBackend::OpenGL_GLSL));
    REQUIRE_FALSE(
        WritebackDefault(FireEmblemFortunesWeaveProgramId, RendererBackend::OpenGL_GLASM));
    REQUIRE_FALSE(
        WritebackDefault(FireEmblemFortunesWeaveProgramId, RendererBackend::OpenGL_SPIRV));
}

TEST_CASE("A stale-page skip gives zeros by default only in Ocarina of Time",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::WritebackSwitches;
    // Post-process targets wash out after the map (#117): the skip leaves recycled host memory.
    REQUIRE(StaleSkipZero(OcarinaOfTimeProgramId, nullptr));
    REQUIRE_FALSE(StaleSkipZero(0, nullptr));
    REQUIRE_FALSE(StaleSkipZero(OcarinaOfTimeProgramId, "0"));
    REQUIRE(StaleSkipZero(0, "1"));
    REQUIRE(StaleSkipZero(OcarinaOfTimeProgramId, "1"));
}

TEST_CASE("The dropped-image write-back switch is off by default and read at start",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::WritebackSwitches;
    const char* const previous = std::getenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK");
        }
        ReadSwitch();
    };

    unsetenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK");
    ReadSwitch();
    REQUIRE_FALSE(GpuDropWriteback());

    setenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK", "0", 1);
    ReadSwitch();
    REQUIRE_FALSE(GpuDropWriteback());

    // Set after the read: the switch keeps what it read until the next ReadSwitch.
    setenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK", "1", 1);
    REQUIRE_FALSE(GpuDropWriteback());
    ReadSwitch();
    REQUIRE(GpuDropWriteback());
}

TEST_CASE("The keep-GPU-depth switch is off by default and read at start",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::WritebackSwitches;
    const char* const previous = std::getenv("EDEN_NX2_TC_KEEP_GPU_DEPTH");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_TC_KEEP_GPU_DEPTH", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_TC_KEEP_GPU_DEPTH");
        }
        ReadSwitch();
    };

    unsetenv("EDEN_NX2_TC_KEEP_GPU_DEPTH");
    ReadSwitch();
    REQUIRE_FALSE(KeepGpuDepth());

    setenv("EDEN_NX2_TC_KEEP_GPU_DEPTH", "0", 1);
    ReadSwitch();
    REQUIRE_FALSE(KeepGpuDepth());

    // Set after the read: the switch keeps what it read until the next ReadSwitch.
    setenv("EDEN_NX2_TC_KEEP_GPU_DEPTH", "1", 1);
    REQUIRE_FALSE(KeepGpuDepth());
    ReadSwitch();
    REQUIRE(KeepGpuDepth());
}

TEST_CASE("A GPU depth image that a newer depth image overlaps is not kept",
          "[video_core][texture_cache][writeback]") {
    // #197: Ocarina of Time resizes one depth map at a GPU address across frames; keeping every
    // old size grew the driver memory until VK_ERROR_OUT_OF_DEVICE_MEMORY.
    using namespace VideoCommon::WritebackSwitches;
    REQUIRE(KeepGpuDepthImage(true, true, false, true, false));
    REQUIRE_FALSE(KeepGpuDepthImage(true, true, false, true, true));
    REQUIRE_FALSE(KeepGpuDepthImage(false, true, false, true, false));
    REQUIRE_FALSE(KeepGpuDepthImage(true, false, false, true, false));
    REQUIRE_FALSE(KeepGpuDepthImage(true, true, true, true, false));
    REQUIRE_FALSE(KeepGpuDepthImage(true, true, false, false, false));
}

TEST_CASE("The download cover switch is off by default and read at start",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::WritebackSwitches;
    const char* const previous = std::getenv("EDEN_NX2_TC_DOWNLOAD_COVERS");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_TC_DOWNLOAD_COVERS", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_TC_DOWNLOAD_COVERS");
        }
        ReadSwitch();
    };

    unsetenv("EDEN_NX2_TC_DOWNLOAD_COVERS");
    ReadSwitch();
    REQUIRE_FALSE(SkipCoveredDownloads());

    setenv("EDEN_NX2_TC_DOWNLOAD_COVERS", "0", 1);
    ReadSwitch();
    REQUIRE_FALSE(SkipCoveredDownloads());

    // Set after the read: the switch keeps what it read until the next ReadSwitch.
    setenv("EDEN_NX2_TC_DOWNLOAD_COVERS", "1", 1);
    REQUIRE_FALSE(SkipCoveredDownloads());
    ReadSwitch();
    REQUIRE(SkipCoveredDownloads());
}

TEST_CASE("The keep-recreated switch is off by default and read at start",
          "[video_core][texture_cache][writeback]") {
    using namespace VideoCommon::RecreatedImageSwitches;
    const char* const previous = std::getenv("EDEN_NX2_TC_KEEP_RECREATED");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_TC_KEEP_RECREATED", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_TC_KEEP_RECREATED");
        }
        ReadSwitch();
    };

    unsetenv("EDEN_NX2_TC_KEEP_RECREATED");
    ReadSwitch();
    REQUIRE_FALSE(KeepRecreated());

    setenv("EDEN_NX2_TC_KEEP_RECREATED", "0", 1);
    ReadSwitch();
    REQUIRE_FALSE(KeepRecreated());

    // Set after the read: the switch keeps what it read until the next ReadSwitch.
    setenv("EDEN_NX2_TC_KEEP_RECREATED", "1", 1);
    REQUIRE_FALSE(KeepRecreated());
    ReadSwitch();
    REQUIRE(KeepRecreated());
}
