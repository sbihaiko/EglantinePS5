// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/engines/fermi_2d.h"
#include "video_core/fermi2d_dst_bytes.h"
#include "video_core/nx2_port_switches.h"

TEST_CASE("A pitch-linear 2D blit writes its pitch times its height", "[video_core][fermi2d]") {
    Tegra::Engines::Fermi2D::Surface dst{};
    dst.format = Tegra::RenderTargetFormat::R32G32B32A32_FLOAT;
    dst.linear = Tegra::Engines::Fermi2D::MemoryLayout::Pitch;
    dst.pitch = 256;
    dst.width = 4;
    dst.height = 4;
    dst.depth = 1;
    REQUIRE(VideoCore::Fermi2DDstBytes(dst) == u64{1024});
}

TEST_CASE("A block-linear 2D blit writes whole GOBs", "[video_core][fermi2d]") {
    // 4 pixels of 16 bytes make 64 bytes a row, and 8 rows fill one 512-byte GOB.
    Tegra::Engines::Fermi2D::Surface dst{};
    dst.format = Tegra::RenderTargetFormat::R32G32B32A32_FLOAT;
    dst.linear = Tegra::Engines::Fermi2D::MemoryLayout::BlockLinear;
    dst.width = 4;
    dst.height = 8;
    dst.depth = 1;
    REQUIRE(VideoCore::Fermi2DDstBytes(dst) == u64{512});
}

TEST_CASE("A 2D blit to an unknown format leaves its write unplaced", "[video_core][fermi2d]") {
    Tegra::Engines::Fermi2D::Surface dst{};
    dst.format = Tegra::RenderTargetFormat::NONE;
    dst.linear = Tegra::Engines::Fermi2D::MemoryLayout::Pitch;
    dst.pitch = 256;
    dst.height = 4;
    REQUIRE_FALSE(VideoCore::Fermi2DDstBytes(dst).has_value());
}

TEST_CASE("EDEN_NX2_PORT_FERMI2D_DST is read once at start and is off by default",
          "[video_core][fermi2d]") {
    using namespace VideoCore::PortSwitches;
    SCOPE_EXIT {
        unsetenv("EDEN_NX2_PORT_FERMI2D_DST");
        ReadSwitch();
    };
    unsetenv("EDEN_NX2_PORT_FERMI2D_DST");
    ReadSwitch();
    REQUIRE_FALSE(Fermi2DDst());
    setenv("EDEN_NX2_PORT_FERMI2D_DST", "1", 1);
    ReadSwitch();
    REQUIRE(Fermi2DDst());
}
