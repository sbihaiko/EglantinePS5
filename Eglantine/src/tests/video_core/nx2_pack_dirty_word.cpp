// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_render_view.h"

TEST_CASE("PackDirtyWord writes the registers of one dirty word in bit order",
          "[video_core][nx2]") {
    std::array<u32, 256> regs{};
    for (u32 index = 0; index < regs.size(); ++index) {
        regs[index] = 0x1000 + index;
    }
    // Word 2 covers registers 128 to 191, so bits 0, 5 and 63 name registers 128, 133 and 191.
    const u64 bits = (u64{1} << 0) | (u64{1} << 5) | (u64{1} << 63);
    std::array<VideoCommon::Nx2RenderView::RegPair, 3> out{};
    auto* const end = VideoCommon::Nx2RenderView::PackDirtyWord(2, bits, regs, out.data());
    REQUIRE(end == out.data() + out.size());
    REQUIRE(out[0].index == 128);
    REQUIRE(out[0].value == 0x1080);
    REQUIRE(out[1].index == 133);
    REQUIRE(out[1].value == 0x1085);
    REQUIRE(out[2].index == 191);
    REQUIRE(out[2].value == 0x10BF);
}

TEST_CASE("EDEN_NX2_PORT_PACK_ONE_WORD is read once at start and is off by default",
          "[video_core][nx2]") {
    using namespace VideoCore::PortSwitches;
    SCOPE_EXIT {
        unsetenv("EDEN_NX2_PORT_PACK_ONE_WORD");
        ReadSwitch();
    };
    unsetenv("EDEN_NX2_PORT_PACK_ONE_WORD");
    ReadSwitch();
    REQUIRE_FALSE(PackOneWord());
    setenv("EDEN_NX2_PORT_PACK_ONE_WORD", "1", 1);
    ReadSwitch();
    REQUIRE(PackOneWord());
}
