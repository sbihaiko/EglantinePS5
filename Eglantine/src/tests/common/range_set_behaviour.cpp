// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/range_sets.h"
#include "common/range_sets.inc"

namespace {

using Range = std::pair<u64, u64>;
using Ranges = std::vector<Range>;

Ranges Collect(const Common::RangeSet<u64>& set) {
    Ranges ranges;
    set.ForEach([&](u64 lower, u64 upper) { ranges.emplace_back(lower, upper); });
    return ranges;
}

} // Anonymous namespace

TEST_CASE("RangeSet adds adjacent and overlapping ranges into one", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 10);
    REQUIRE(Collect(set) == Ranges{{100, 110}});

    // Touching the upper end joins.
    set.Add(110, 10);
    REQUIRE(Collect(set) == Ranges{{100, 120}});

    // Touching the lower end joins.
    set.Add(90, 10);
    REQUIRE(Collect(set) == Ranges{{90, 120}});

    // An overlapping add keeps one range.
    set.Add(80, 20);
    REQUIRE(Collect(set) == Ranges{{80, 120}});

    // A range that reaches across a gap joins the two neighbours.
    set.Add(150, 10);
    set.Add(200, 10);
    REQUIRE(Collect(set) == Ranges{{80, 120}, {150, 160}, {200, 210}});
    set.Add(120, 30);
    REQUIRE(Collect(set) == Ranges{{80, 160}, {200, 210}});
    set.Add(160, 40);
    REQUIRE(Collect(set) == Ranges{{80, 210}});
}

TEST_CASE("RangeSet adds an inner range without growing the set", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    set.Add(120, 10);
    set.Add(180, 10);
    REQUIRE(Collect(set) == Ranges{{100, 200}});
    REQUIRE_FALSE(set.Empty());
}

TEST_CASE("RangeSet stays sorted and disjoint when adds come out of order", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(400, 10);
    set.Add(100, 10);
    set.Add(300, 10);
    set.Add(200, 10);
    REQUIRE(Collect(set) == Ranges{{100, 110}, {200, 210}, {300, 310}, {400, 410}});

    // Two adds that fill the gaps join all five ranges.
    set.Add(110, 90);
    REQUIRE(Collect(set) == Ranges{{100, 210}, {300, 310}, {400, 410}});
    set.Add(210, 90);
    REQUIRE(Collect(set) == Ranges{{100, 310}, {400, 410}});
    set.Add(310, 90);
    REQUIRE(Collect(set) == Ranges{{100, 410}});
}

TEST_CASE("RangeSet subtract splits a range in its middle", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    set.Subtract(140, 20);
    REQUIRE(Collect(set) == Ranges{{100, 140}, {160, 200}});
}

TEST_CASE("RangeSet subtract clips either end and clears on a full cut", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    set.Subtract(100, 10); // Clips the lower end.
    REQUIRE(Collect(set) == Ranges{{110, 200}});
    set.Subtract(190, 10); // Clips the upper end.
    REQUIRE(Collect(set) == Ranges{{110, 190}});
    set.Subtract(120, 50); // Splits the middle.
    REQUIRE(Collect(set) == Ranges{{110, 120}, {170, 190}});
    set.Subtract(0, 1000); // Covers everything.
    REQUIRE(set.Empty());
    REQUIRE(Collect(set).empty());
}

TEST_CASE("RangeSet subtract removes a range that spans several neighbours", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 10);
    set.Add(200, 10);
    set.Add(300, 10);
    set.Subtract(110, 90); // Only the gap between the first two.
    REQUIRE(Collect(set) == Ranges{{100, 110}, {200, 210}, {300, 310}});
    set.Subtract(90, 230); // Covers all three.
    REQUIRE(set.Empty());
}

TEST_CASE("RangeSet ignores empty and wrapping ranges", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 10);
    set.Add(50, 0);
    set.Add(120, 0);
    set.Subtract(50, 0);
    set.Subtract(120, 0);
    REQUIRE(Collect(set) == Ranges{{100, 110}});

    // A size that wraps the address type adds and subtracts nothing.
    set.Add(100, ~u64{0});
    set.Subtract(105, ~u64{0});
    REQUIRE(Collect(set) == Ranges{{100, 110}});
}

TEST_CASE("RangeSet iterates only the part of a query it holds", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    set.Add(300, 100);

    Ranges visited;
    set.ForEachInRange(120, 60, [&](u64 lower, u64 upper) {
        visited.emplace_back(lower, upper);
    });
    REQUIRE(visited == Ranges{{120, 180}});

    visited.clear();
    set.ForEachInRange(80, 300, [&](u64 lower, u64 upper) {
        visited.emplace_back(lower, upper);
    });
    REQUIRE(visited == Ranges{{100, 200}, {300, 380}});

    visited.clear();
    set.ForEachInRange(200, 100, [&](u64, u64) { visited.emplace_back(0, 0); });
    REQUIRE(visited.empty());

    set.ForEachInRange(400, 0, [&](u64, u64) { visited.emplace_back(0, 0); });
    REQUIRE(visited.empty());
}

TEST_CASE("RangeSet intersects only what it holds", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    REQUIRE_FALSE(set.Intersects(0, 100));
    REQUIRE_FALSE(set.Intersects(200, 100));
    REQUIRE(set.Intersects(99, 2));
    REQUIRE(set.Intersects(150, 10));
    REQUIRE(set.Intersects(150, 100));
    REQUIRE_FALSE(set.Intersects(150, 0));
    REQUIRE_FALSE(Common::RangeSet<u64>{}.Intersects(0, ~u64{0}));
}

TEST_CASE("RangeSet clear empties the set and keeps it usable", "[range_sets]") {
    Common::RangeSet<u64> set;
    set.Add(100, 100);
    set.Clear();
    REQUIRE(set.Empty());
    REQUIRE_FALSE(set.Intersects(100, 100));
    set.Add(50, 10);
    REQUIRE(Collect(set) == Ranges{{50, 60}});
}
