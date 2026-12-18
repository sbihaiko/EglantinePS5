// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/page_filter.h"

using VideoCommon::PageFilter;

namespace {
constexpr u64 Page = 0x1000;
}

TEST_CASE("Page filter reports nothing before any mark", "[video_core][page_filter]") {
    PageFilter filter;
    CHECK_FALSE(filter.Any(0, Page));
    CHECK_FALSE(filter.Any(0x1234'5000, 64 * Page));
    CHECK_FALSE(filter.Any(0, 0));
}

TEST_CASE("Page filter covers every page a mark touches", "[video_core][page_filter]") {
    PageFilter filter;
    filter.Mark(3 * Page + 0x10, 2 * Page);
    CHECK_FALSE(filter.Any(2 * Page, Page));
    CHECK(filter.Any(3 * Page, 1));
    CHECK(filter.Any(4 * Page, Page));
    CHECK(filter.Any(5 * Page, 1));
    CHECK_FALSE(filter.Any(6 * Page, Page));
    CHECK(filter.Any(0, 16 * Page));
}

TEST_CASE("Page filter handles marks across 64-page words", "[video_core][page_filter]") {
    PageFilter filter;
    filter.Mark(60 * Page, 200 * Page);
    CHECK_FALSE(filter.Any(59 * Page, Page));
    CHECK(filter.Any(60 * Page, Page));
    CHECK(filter.Any(63 * Page, 2 * Page));
    CHECK(filter.Any(128 * Page, 64 * Page));
    CHECK(filter.Any(259 * Page, Page));
    CHECK_FALSE(filter.Any(260 * Page, Page));
}

TEST_CASE("Page filter ignores empty marks", "[video_core][page_filter]") {
    PageFilter filter;
    filter.Mark(8 * Page, 0);
    CHECK_FALSE(filter.Any(8 * Page, Page));
}

TEST_CASE("Page filter answers conservatively outside its range", "[video_core][page_filter]") {
    constexpr u64 Limit = u64{1} << 36;
    PageFilter filter;
    CHECK(filter.Any(Limit, Page));
    CHECK_FALSE(filter.Any(0, Page));

    filter.Mark(Limit, Page);
    CHECK(filter.Any(Limit, Page));
    CHECK_FALSE(filter.Any(0, Page));
}

TEST_CASE("Page filter MarkAdded reports only pages that were clear",
          "[video_core][page_filter]") {
    PageFilter filter;
    CHECK_FALSE(filter.MarkAdded(0, 0));
    CHECK(filter.MarkAdded(3 * Page, 2 * Page));
    CHECK_FALSE(filter.MarkAdded(3 * Page, 2 * Page));
    CHECK_FALSE(filter.MarkAdded(4 * Page, Page));
    CHECK(filter.MarkAdded(5 * Page, Page));
    CHECK_FALSE(filter.MarkAdded(5 * Page, Page));

    const u64 generation = filter.Generation();
    CHECK_FALSE(filter.MarkAdded(3 * Page, Page));
    CHECK(filter.Generation() == generation);
    CHECK(filter.MarkAdded(100 * Page, Page));
    CHECK(filter.Generation() == generation + 1);

    constexpr u64 Limit = u64{1} << 36;
    CHECK(filter.MarkAdded(Limit, Page));
    CHECK_FALSE(filter.Any(0xffff'ffff'f000, 0));
}

TEST_CASE("Fast page bitmap marks and reports pages", "[video_core][page_filter]") {
    VideoCommon::FastPageBitmap bitmap;
    CHECK_FALSE(bitmap.Any(0, Page));
    CHECK_FALSE(bitmap.Any(0, 0));
    CHECK_FALSE(bitmap.MarkAdded(3 * Page, 0));

    CHECK(bitmap.MarkAdded(3 * Page + 0x10, 2 * Page));
    CHECK_FALSE(bitmap.MarkAdded(3 * Page + 0x10, 2 * Page));
    CHECK_FALSE(bitmap.Any(2 * Page, Page));
    CHECK(bitmap.Any(3 * Page, 1));
    CHECK(bitmap.Any(4 * Page, Page));
    CHECK(bitmap.Any(5 * Page, 1));
    CHECK_FALSE(bitmap.Any(6 * Page, Page));

    // The single-page fast path still records a page after another page was marked.
    bitmap.Mark(10 * Page, Page);
    CHECK(bitmap.Any(10 * Page, Page));
    bitmap.Mark(11 * Page, Page);
    bitmap.Mark(10 * Page, Page);
    CHECK(bitmap.Any(10 * Page, Page));
    CHECK(bitmap.Any(11 * Page, Page));
    CHECK_FALSE(bitmap.Any(20 * Page, Page));

    VideoCommon::FastPageBitmap wide;
    wide.Mark(60 * Page, 200 * Page);
    CHECK_FALSE(wide.Any(59 * Page, Page));
    CHECK(wide.Any(60 * Page, Page));
    CHECK(wide.Any(128 * Page, 64 * Page));
    CHECK(wide.Any(259 * Page, Page));
    CHECK_FALSE(wide.Any(260 * Page, Page));
    CHECK(wide.MarkAdded(260 * Page, Page));
    CHECK_FALSE(wide.MarkAdded(260 * Page, Page));
    CHECK_FALSE(wide.Any(261 * Page, Page));

    constexpr u64 Limit = u64{1} << 36;
    CHECK(bitmap.Any(Limit, Page));
    CHECK(bitmap.MarkAdded(Limit, Page));
    bitmap.Mark(Limit, Page);
    CHECK(bitmap.Any(Limit, Page));
}
