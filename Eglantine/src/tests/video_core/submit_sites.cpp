// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/submit_sites.h"

namespace {

using Vulkan::SubmitSiteFileName;
using Vulkan::SubmitSiteKind;
using Vulkan::SubmitSiteTable;

constexpr const char* FileA = "src/video_core/renderer_vulkan/vk_rasterizer.cpp";
constexpr const char* FileB = "src/video_core/renderer_vulkan/vk_fence_manager.cpp";
constexpr const char* Kick = "fence kick (query report)";

} // namespace

TEST_CASE("Submit sites count by site, kind and cause, largest first",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    table.Count(SubmitSiteKind::Submit, FileA, 10, nullptr);
    table.Count(SubmitSiteKind::Submit, FileB, 20, Kick);
    table.Count(SubmitSiteKind::Submit, FileB, 20, Kick);
    table.Count(SubmitSiteKind::Deferred, FileB, 20, Kick);
    table.Count(SubmitSiteKind::Finish, FileA, 10, nullptr);

    const auto snapshot = table.Take();
    REQUIRE(snapshot.used == 4);
    REQUIRE(snapshot.dropped == 0);
    REQUIRE(snapshot.sites[0].file == FileB);
    REQUIRE(snapshot.sites[0].cause == Kick);
    REQUIRE(snapshot.sites[0].kind == SubmitSiteKind::Submit);
    REQUIRE(snapshot.sites[0].count == 2);
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Submit)] == 3);
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Finish)] == 1);
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Deferred)] == 1);
}

TEST_CASE("Submit sites drop new sites past the limit and empty on take",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    for (u32 line = 0; line < SubmitSiteTable::MaxSites + 3; ++line) {
        table.Count(SubmitSiteKind::Submit, FileA, line, nullptr);
    }
    table.Count(SubmitSiteKind::Submit, FileA, 0, nullptr);

    const auto full = table.Take();
    REQUIRE(full.used == SubmitSiteTable::MaxSites);
    REQUIRE(full.dropped == 3);
    REQUIRE(full.sites[0].count == 2);
    REQUIRE(full.totals[static_cast<size_t>(SubmitSiteKind::Submit)] ==
            SubmitSiteTable::MaxSites + 1);

    const auto empty = table.Take();
    REQUIRE(empty.used == 0);
    REQUIRE(empty.dropped == 0);
}

TEST_CASE("Submit site file names drop their directories", "[video_core][submit_sites]") {
    STATIC_REQUIRE(SubmitSiteFileName("a/b/vk_scheduler.cpp") == "vk_scheduler.cpp");
    STATIC_REQUIRE(SubmitSiteFileName("a\\b\\vk_scheduler.cpp") == "vk_scheduler.cpp");
    STATIC_REQUIRE(SubmitSiteFileName("vk_scheduler.cpp") == "vk_scheduler.cpp");
}
