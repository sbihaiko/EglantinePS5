// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/submit_sites.h"

namespace {

using Vulkan::FoldSubmitSites;
using Vulkan::FormatSubmitSites;
using Vulkan::SubmitSiteFileName;
using Vulkan::SubmitSiteKind;
using Vulkan::SubmitSitePerFrame;
using Vulkan::SubmitSiteReportSize;
using Vulkan::SubmitSiteReportTop;
using Vulkan::SubmitSiteTable;
using Vulkan::SubmitSiteWindow;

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
    // 64 stored events, 3 dropped events for the sites past the limit, and one repeat.
    REQUIRE(full.totals[static_cast<size_t>(SubmitSiteKind::Submit)] ==
            SubmitSiteTable::MaxSites + 4);

    const auto empty = table.Take();
    REQUIRE(empty.used == 0);
    REQUIRE(empty.dropped == 0);
}

TEST_CASE("Submit sites count a dropped site in its kind total",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    for (u32 line = 0; line < SubmitSiteTable::MaxSites; ++line) {
        table.Count(SubmitSiteKind::Submit, FileA, line, nullptr);
    }
    for (u32 line = 0; line < 3; ++line) {
        table.Count(SubmitSiteKind::Finish, FileB, line, nullptr);
    }
    table.Count(SubmitSiteKind::Deferred, FileB, 20, Kick);

    const auto snapshot = table.Take();
    REQUIRE(snapshot.used == SubmitSiteTable::MaxSites);
    REQUIRE(snapshot.dropped == 4);
    // The sites after the 64th have no line of their own, but the totals still hold them.
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Submit)] ==
            SubmitSiteTable::MaxSites);
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Finish)] == 3);
    REQUIRE(snapshot.totals[static_cast<size_t>(SubmitSiteKind::Deferred)] == 1);
}

TEST_CASE("Submit site file names drop their directories", "[video_core][submit_sites]") {
    STATIC_REQUIRE(SubmitSiteFileName("a/b/vk_scheduler.cpp") == "vk_scheduler.cpp");
    STATIC_REQUIRE(SubmitSiteFileName("a\\b\\vk_scheduler.cpp") == "vk_scheduler.cpp");
    STATIC_REQUIRE(SubmitSiteFileName("vk_scheduler.cpp") == "vk_scheduler.cpp");
}

TEST_CASE("Submit sites per frame divide by presented frames", "[video_core][submit_sites]") {
    STATIC_REQUIRE(SubmitSitePerFrame(300, 20) == 15.0);
    STATIC_REQUIRE(!SubmitSitePerFrame(300, 0).has_value());
    STATIC_REQUIRE(SubmitSitePerFrame(0, 20) == 0.0);
}

TEST_CASE("Submit sites fold everything past the top into one count",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    for (u32 line = 0; line < SubmitSiteReportTop + 4; ++line) {
        for (u32 i = 0; i <= line; ++i) {
            table.Count(SubmitSiteKind::Submit, FileA, line, nullptr);
        }
    }
    const auto snapshot = table.Take();
    const auto fold = FoldSubmitSites(snapshot, SubmitSiteReportTop);
    REQUIRE(fold.shown == SubmitSiteReportTop);
    REQUIRE(fold.other_sites == 4);
    // Lines 0..3 are the smallest: 1 + 2 + 3 + 4 submissions.
    REQUIRE(fold.other_count == 10);

    const auto small = FoldSubmitSites(snapshot, snapshot.used + 1);
    REQUIRE(small.shown == snapshot.used);
    REQUIRE(small.other_sites == 0);
    REQUIRE(small.other_count == 0);
}

TEST_CASE("Submit sites report gives frames and per-frame rates in one buffer",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    for (int i = 0; i < 40; ++i) {
        table.Count(SubmitSiteKind::Submit, FileB, 20, Kick);
    }
    table.Count(SubmitSiteKind::Finish, FileA, 10, nullptr);
    table.Count(SubmitSiteKind::Finish, FileA, 10, nullptr);
    char buffer[SubmitSiteReportSize];
    const SubmitSiteWindow window{5'000'000'000ULL, 20, 7, 41};
    const std::string report{buffer,
                             FormatSubmitSites(buffer, sizeof(buffer), table.Take(), window)};
    REQUIRE(report ==
            "EDEN_SUBMIT_SITES window_ms=5000 frames=20 submits=40 finishes=2 per_frame=2.10 "
            "deferred=0 with_upload=7 queue_submits=41 sites_dropped=0\n"
            "EDEN_SUBMIT_SITE kind=submit per_s=8.0 per_frame=2.00 count=40 "
            "site=vk_fence_manager.cpp:20 cause=fence kick (query report)\n"
            "EDEN_SUBMIT_SITE kind=finish per_s=0.4 per_frame=0.10 count=2 "
            "site=vk_rasterizer.cpp:10 cause=-\n");
}

TEST_CASE("Submit sites report prints the top sites, one other line and no rate without frames",
          "[video_core][submit_sites]") {
    SubmitSiteTable table;
    for (u32 line = 0; line < SubmitSiteReportTop + 2; ++line) {
        table.Count(SubmitSiteKind::Deferred, FileA, line, nullptr);
    }
    char buffer[SubmitSiteReportSize];
    const std::string report{buffer,
                             FormatSubmitSites(buffer, sizeof(buffer), table.Take(),
                                               SubmitSiteWindow{1'000'000'000ULL, 0, 0, 0})};
    size_t lines = 0;
    for (const char c : report) {
        lines += c == '\n' ? 1 : 0;
    }
    REQUIRE(lines == 1 + SubmitSiteReportTop + 1);
    REQUIRE(report.find("frames=0 submits=0 finishes=0 per_frame=- deferred=18 ") !=
            std::string::npos);
    REQUIRE(report.ends_with("EDEN_SUBMIT_SITE kind=other per_s=2.0 per_frame=- count=2 "
                             "sites=2\n"));
}

TEST_CASE("Submit sites report keeps whole lines and marks a cut", "[video_core][submit_sites]") {
    SubmitSiteTable table;
    table.Count(SubmitSiteKind::Submit, FileB, 20, Kick);
    char buffer[200];
    const std::string report{buffer,
                             FormatSubmitSites(buffer, sizeof(buffer), table.Take(),
                                               SubmitSiteWindow{1'000'000'000ULL, 1, 0, 1})};
    REQUIRE(report.size() < sizeof(buffer));
    REQUIRE(report.starts_with("EDEN_SUBMIT_SITES window_ms=1000 frames=1 "));
    REQUIRE(report.ends_with("sites_dropped=0\nEDEN_SUBMIT_SITES_CUT\n"));
    REQUIRE(FormatSubmitSites(buffer, 8, table.Take(), SubmitSiteWindow{}) == 0);
}
