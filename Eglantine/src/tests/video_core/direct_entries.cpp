// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #132 item 6: EDEN_NX2_PORT_DIRECT_ENTRIES captures into a fixed 24-entry array. The
// rasterizer path only runs with Vulkan, so its bound predicate is a host header.

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/direct_entries.h"

TEST_CASE("The direct descriptor capture accepts at most 24 entries",
          "[video_core][direct_entries]") {
    CHECK(Vulkan::DirectEntryCapacity == 24);
    CHECK(Vulkan::DirectEntriesFit(0));
    CHECK(Vulkan::DirectEntriesFit(24));
    CHECK_FALSE(Vulkan::DirectEntriesFit(25));
}
