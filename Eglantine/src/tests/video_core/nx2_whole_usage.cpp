// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_whole_usage.h"

// EDEN_NX2_PORT_WHOLE_USAGE (#38): the whole-buffer Vulkan usage tracking of Lichii cc549b0d15
// (PR 3246). A buffer that was not uploaded for more than 64 stamps is tracked as a whole buffer
// instead of per range, and a range tracked in the fine window is skipped when it repeats one of
// the two last tracked ranges. The switch is off by default and read from the environment at
// start.
TEST_CASE("EDEN_NX2_PORT_WHOLE_USAGE is off by default and read at start",
          "[video_core][nx2_port_whole_usage]") {
    using VideoCore::PortSwitches::WholeUsage;
    unsetenv("EDEN_NX2_PORT_WHOLE_USAGE");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(WholeUsage());
    setenv("EDEN_NX2_PORT_WHOLE_USAGE", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(WholeUsage());
    setenv("EDEN_NX2_PORT_WHOLE_USAGE", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(WholeUsage());
    unsetenv("EDEN_NX2_PORT_WHOLE_USAGE");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(WholeUsage());
}

// EDEN_NX2_PORT_WHOLE_USAGE (#38): a buffer never uploaded, or uploaded more than 64 stamps ago,
// takes the whole-buffer path; an upload inside the last 64 stamps keeps the fine range path.
TEST_CASE("A buffer takes the whole-buffer path outside the 64-stamp upload window",
          "[video_core][nx2_port_whole_usage]") {
    using VideoCommon::Nx2WholeUsageUsesWhole;
    CHECK(Nx2WholeUsageUsesWhole(0, 0));
    CHECK(Nx2WholeUsageUsesWhole(0, 100));
    CHECK_FALSE(Nx2WholeUsageUsesWhole(100, 100));
    CHECK_FALSE(Nx2WholeUsageUsesWhole(100, 164));
    CHECK(Nx2WholeUsageUsesWhole(100, 165));
    CHECK(Nx2WholeUsageUsesWhole(100, 500));
}

// EDEN_NX2_PORT_WHOLE_USAGE (#38): the fast usage stamp applies only while the last usage tick
// is still unmapped, and the previous tick is absent, also unmapped, or pinned to the current
// cached GPU tick. Otherwise the slow path must run.
TEST_CASE("A usage stamp is reused only while the last use is unmapped and the previous one is free",
          "[video_core][nx2_port_whole_usage]") {
    using VideoCommon::Nx2WholeUsageFastHit;
    // The last use is in the open tick: mapped cursor is behind it.
    CHECK(Nx2WholeUsageFastHit(200, 150, 0, ~u64{0}, 120));
    // The last use is already mapped: never a fast hit.
    CHECK_FALSE(Nx2WholeUsageFastHit(140, 150, 0, ~u64{0}, 120));
    CHECK_FALSE(Nx2WholeUsageFastHit(140, 150, 180, ~u64{0}, 120));
    // The last use is unmapped and the previous use is unmapped too.
    CHECK(Nx2WholeUsageFastHit(200, 150, 180, ~u64{0}, 120));
    // Both uses mapped: the previous use must be pinned to the cached GPU tick.
    CHECK_FALSE(Nx2WholeUsageFastHit(200, 150, 140, ~u64{0}, 120));
    CHECK(Nx2WholeUsageFastHit(200, 150, 140, 120, 120));
    CHECK_FALSE(Nx2WholeUsageFastHit(200, 150, 140, 130, 120));
    CHECK_FALSE(Nx2WholeUsageFastHit(200, 150, 140, 121, 120));
    CHECK_FALSE(Nx2WholeUsageFastHit(200, 150, 140, 0, 120));
    // An unmapped last use still looks at the pinned GPU tick of a mapped previous use.
    CHECK_FALSE(Nx2WholeUsageFastHit(200, 199, 140, 0, 120));
    CHECK(Nx2WholeUsageFastHit(200, 199, 140, 120, 120));
}

// EDEN_NX2_PORT_WHOLE_USAGE (#38): a range is skipped only when it repeats one of the two last
// tracked offset and size pairs; either half differing is a new range.
TEST_CASE("A tracked range is skipped only when it repeats one of the two cached ranges",
          "[video_core][nx2_port_whole_usage]") {
    using VideoCommon::Nx2WholeUsageSeenRange;
    // Both slots empty.
    CHECK_FALSE(Nx2WholeUsageSeenRange(0x100, 0x40, ~u64{0}, 0, ~u64{0}, 0));
    // Matches the newest slot.
    CHECK(Nx2WholeUsageSeenRange(0x100, 0x40, 0x100, 0x40, 0x200, 0x80));
    // Matches the older slot.
    CHECK(Nx2WholeUsageSeenRange(0x200, 0x80, 0x100, 0x40, 0x200, 0x80));
    // Same offset, different size; same size, different offset.
    CHECK_FALSE(Nx2WholeUsageSeenRange(0x100, 0x80, 0x100, 0x40, 0x200, 0x80));
    CHECK_FALSE(Nx2WholeUsageSeenRange(0x300, 0x40, 0x100, 0x40, 0x200, 0x80));
}
