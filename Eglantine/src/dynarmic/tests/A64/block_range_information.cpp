// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <cstdlib>
#include <initializer_list>
#include <set>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "dynarmic/backend/block_range_information.h"

using namespace Dynarmic;

namespace {

using Info = Backend::BlockRangeInformation<u64>;
constexpr u64 Page = 0x1000;

struct Span {
    u64 first;
    u64 last;
    u64 location;
    bool live;
};

void Add(Info& info, u64 first, u64 last, u64 location) {
    info.AddRange(boost::icl::discrete_interval<u64>::closed(first, last), IR::LocationDescriptor{location});
}

std::set<u64> Invalidate(Info& info, u64 first, u64 last) {
    boost::icl::interval_set<u64> set;
    set.add(boost::icl::discrete_interval<u64>::closed(first, last));
    std::set<u64> locations;
    for (const auto& location : info.InvalidateRanges(set)) {
        locations.insert(location.Value());
    }
    return locations;
}

}  // namespace

TEST_CASE("the page buckets are off by default", "[a64]") {
    // The switch is read once per process, so the default can only be checked while the variable is unset.
    if (std::getenv("EDEN_JIT_PAGE_BUCKETS") != nullptr) {
        return;
    }
    REQUIRE_FALSE(Backend::EdenJitPageBuckets());
    Info info;
    Add(info, 0, 64 * Page - 1, 1);
    REQUIRE(info.BucketCount() == 64);
    REQUIRE(info.LargeRangeCount() == 0);
}

TEST_CASE("the switch off keeps a wide range in every page bucket", "[a64]") {
    Info info{false};
    Add(info, 0, 64 * Page - 1, 1);
    REQUIRE(info.BucketCount() == 64);
    REQUIRE(info.LargeRangeCount() == 0);
}

TEST_CASE("ranges of MaxPagesPerRange pages or more go to the large-range list", "[a64]") {
    Info info{true};
    Add(info, 0, 63 * Page - 1, 1);
    REQUIRE(info.BucketCount() == 63);
    REQUIRE(info.LargeRangeCount() == 0);

    Add(info, 0, 64 * Page - 1, 2);
    REQUIRE(info.LargeRangeCount() == 1);
    REQUIRE(info.BucketCount() == 63);

    Add(info, 1ULL << 40, (1ULL << 40) + (1ULL << 30) - 1, 3);
    REQUIRE(info.LargeRangeCount() == 2);
    REQUIRE(info.BucketCount() == 63);
}

TEST_CASE("a one-page invalidation reads one bucket with the switch on", "[a64]") {
    Info info{true};
    Add(info, 5 * Page, 6 * Page + 0x10, 1);
    Add(info, 9 * Page, 9 * Page + 0x10, 2);

    const u64 reads = info.BucketReads();
    REQUIRE(Invalidate(info, 5 * Page + 0x100, 5 * Page + 0x100) == std::set<u64>{1});
    REQUIRE(info.BucketReads() - reads == 1);

    const u64 idle = info.BucketReads();
    REQUIRE(Invalidate(info, 7 * Page, 7 * Page + 1).empty());
    REQUIRE(info.BucketReads() == idle);
}

TEST_CASE("a cache clear empties the page buckets and the large-range list", "[a64]") {
    Info info{true};
    Add(info, 0, 3 * Page, 1);
    Add(info, 0, 100 * Page, 2);
    REQUIRE(info.BucketCount() == 4);
    REQUIRE(info.LargeRangeCount() == 1);

    info.ClearCache();
    REQUIRE(info.BucketCount() == 0);
    REQUIRE(info.LargeRangeCount() == 0);
    REQUIRE(Invalidate(info, 0, 200 * Page).empty());
}

TEST_CASE("the page buckets return the blocks the old structure returns for mixed spans", "[a64]") {
    for (const bool on : {false, true}) {
        Info info{on};
        std::vector<Span> spans;
        u64 state = 0x2545F4914F6CDD1DULL;
        const auto next = [&state] {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return state;
        };

        u64 large_expected = 0;
        for (u64 location = 1; location <= 400; ++location) {
            const u64 kind = next() % 4;
            const u64 length = kind == 0   ? 1 + next() % 0x3000
                               : kind == 1 ? Page * (63 + next() % 2)
                               : kind == 2 ? Page * (200 + next() % 100)
                                           : 1 + next() % (2 * Page);
            const u64 first = next() % (1ULL << 22);
            const u64 last = first + length - 1;
            if ((last >> 12) - (first >> 12) + 1 >= 64) {
                ++large_expected;
            }
            spans.push_back({first, last, location, true});
            Add(info, first, last, location);
        }
        REQUIRE(info.LargeRangeCount() == (on ? large_expected : 0));

        std::set<u64> returned;
        for (int step = 0; step < 300; ++step) {
            const u64 first = next() % (1ULL << 22);
            const u64 kind = next() % 3;
            const u64 length = kind == 0 ? 1 : kind == 1 ? 1 + next() % (3 * Page) : 64 * Page;
            const u64 last = first + length - 1;

            std::set<u64> expected;
            for (auto& span : spans) {
                if (span.live && span.first <= last && first <= span.last) {
                    expected.insert(span.location);
                    span.live = false;
                }
            }
            std::set<u64> fresh;
            for (const u64 location : Invalidate(info, first, last)) {
                if (returned.insert(location).second) {
                    fresh.insert(location);
                }
            }
            REQUIRE(fresh == expected);
        }

        std::set<u64> live;
        for (const auto& span : spans) {
            if (span.live) {
                live.insert(span.location);
            }
        }
        std::set<u64> fresh;
        for (const u64 location : Invalidate(info, 0, 1ULL << 40)) {
            if (returned.insert(location).second) {
                fresh.insert(location);
            }
        }
        REQUIRE(fresh == live);
    }
}
