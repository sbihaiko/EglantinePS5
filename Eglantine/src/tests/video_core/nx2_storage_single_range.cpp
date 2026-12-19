// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_storage_single_range.h"

// EDEN_NX2_PORT_SSBO_SINGLE_RANGE (#38): the single-range storage binding flag of Lichii
// cc549b0d15 (PR 3246). A native or table pointer clamped to one device range whose aligned
// start stays in the 4 KiB page of the pointer is known to be a single range, and
// ResolveMultiRangeStorage returns without querying the virtual ranges. The switch is off by
// default and read from the environment at start.
TEST_CASE("EDEN_NX2_PORT_SSBO_SINGLE_RANGE is off by default and read at start",
          "[video_core][nx2_port_storage_single_range]") {
    using VideoCore::PortSwitches::SsboSingleRange;
    unsetenv("EDEN_NX2_PORT_SSBO_SINGLE_RANGE");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(SsboSingleRange());
    setenv("EDEN_NX2_PORT_SSBO_SINGLE_RANGE", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(SsboSingleRange());
    setenv("EDEN_NX2_PORT_SSBO_SINGLE_RANGE", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(SsboSingleRange());
    unsetenv("EDEN_NX2_PORT_SSBO_SINGLE_RANGE");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(SsboSingleRange());
}

// EDEN_NX2_PORT_SSBO_SINGLE_RANGE (#38): only a native or table pointer whose aligned start
// stays in the pointer's own 4 KiB page is a known single range. A plain NVN buffer pointer
// never is, and an alignment that crosses into the previous page clears the flag.
TEST_CASE("A storage binding is known single-range only for a clamped native or table pointer",
          "[video_core][nx2_port_storage_single_range]") {
    using VideoCommon::Nx2StorageBindingKnownSingle;
    // Native pointer, aligned start in the same page.
    CHECK(Nx2StorageBindingKnownSingle(true, false, 0x1010, 0x1000));
    // Table pointer, already aligned.
    CHECK(Nx2StorageBindingKnownSingle(false, true, 0x2ff0, 0x2ff0));
    // Native pointer whose alignment crosses into the previous page.
    CHECK_FALSE(Nx2StorageBindingKnownSingle(true, false, 0x1000, 0x0800));
    // Table pointer at the last bytes of a page, alignment within the page.
    CHECK(Nx2StorageBindingKnownSingle(false, true, 0x4ff8, 0x4f00));
    // Plain pointer: never known single-range, even inside one page.
    CHECK_FALSE(Nx2StorageBindingKnownSingle(false, false, 0x1010, 0x1000));
    // Both flags set behave as a clamped pointer.
    CHECK(Nx2StorageBindingKnownSingle(true, true, 0x3030, 0x3000));
}

// EDEN_NX2_PORT_SSBO_SINGLE_RANGE (#38): the multi-range resolution returns early only when
// the binding is known single-range and verification is off; verification and an unknown range
// both run the query.
TEST_CASE("Only a known single-range binding skips the multi-range query without verification",
          "[video_core][nx2_port_storage_single_range]") {
    using VideoCommon::Nx2StorageBindingSkipsMultiRange;
    CHECK(Nx2StorageBindingSkipsMultiRange(true, false));
    CHECK_FALSE(Nx2StorageBindingSkipsMultiRange(true, true));
    CHECK_FALSE(Nx2StorageBindingSkipsMultiRange(false, false));
    CHECK_FALSE(Nx2StorageBindingSkipsMultiRange(false, true));
}
