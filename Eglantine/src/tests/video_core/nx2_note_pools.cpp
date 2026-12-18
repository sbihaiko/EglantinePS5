// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_note_pools.h"
#include "video_core/nx2_port_switches.h"

// EDEN_NX2_PORT_NOTE_POOLS_FAST (#38): the NotePools fast path of Lichii cc549b0d15 (PR 3246).
// A draw that notes the same TIC and TSC pool ranges as the previous one bumps the two pool
// slots' packet without walking the pool ranges. The switch is off by default and read from the
// environment at start.
TEST_CASE("EDEN_NX2_PORT_NOTE_POOLS_FAST is off by default and read at start",
          "[video_core][nx2_port_note_pools]") {
    using VideoCore::PortSwitches::NotePoolsFast;
    unsetenv("EDEN_NX2_PORT_NOTE_POOLS_FAST");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(NotePoolsFast());
    setenv("EDEN_NX2_PORT_NOTE_POOLS_FAST", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(NotePoolsFast());
    setenv("EDEN_NX2_PORT_NOTE_POOLS_FAST", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(NotePoolsFast());
    unsetenv("EDEN_NX2_PORT_NOTE_POOLS_FAST");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(NotePoolsFast());
}

// EDEN_NX2_PORT_NOTE_POOLS_FAST (#38): the fast path applies only when all four noted pool
// fields match the cache; any changed field falls through to the slow path's range update.
TEST_CASE("NotePools hits its cache only for the same TIC and TSC pool ranges",
          "[video_core][nx2_port_note_pools]") {
    using VideoCommon::Nx2NotePoolsCache;
    using VideoCommon::Nx2NotePoolsHit;
    const Nx2NotePoolsCache cache{
        .tic = 0x1000,
        .tic_size = 0x200,
        .tsc = 0x4000,
        .tsc_size = 0x100,
        .tic_slot = 0,
        .tsc_slot = 1,
    };
    CHECK(Nx2NotePoolsHit(cache, 0x1000, 0x200, 0x4000, 0x100));
    CHECK_FALSE(Nx2NotePoolsHit(cache, 0x2000, 0x200, 0x4000, 0x100));
    CHECK_FALSE(Nx2NotePoolsHit(cache, 0x1000, 0x300, 0x4000, 0x100));
    CHECK_FALSE(Nx2NotePoolsHit(cache, 0x1000, 0x200, 0x5000, 0x100));
    CHECK_FALSE(Nx2NotePoolsHit(cache, 0x1000, 0x200, 0x4000, 0x200));
}

// EDEN_NX2_PORT_NOTE_POOLS_FAST (#38): a noted range reuses the slot that already holds it, else
// the slot with the oldest packet; an empty range takes no slot and leaves the array alone.
TEST_CASE("A noted pool range picks its existing slot or the oldest packet slot",
          "[video_core][nx2_port_note_pools]") {
    using VideoCommon::Nx2NotePoolNoSlot;
    using VideoCommon::Nx2NotePoolRange;
    using VideoCommon::Nx2PoolRangeSlots;
    using VideoCommon::Nx2PoolRange;
    std::array<Nx2PoolRange, Nx2PoolRangeSlots> ranges{};

    CHECK(Nx2NotePoolRange(ranges, 0, 0x200, 5) == Nx2NotePoolNoSlot);
    CHECK(Nx2NotePoolRange(ranges, 0x1000, 0, 5) == Nx2NotePoolNoSlot);
    CHECK(ranges[0].packet == 0);

    // Empty cache: the first range takes slot 0.
    CHECK(Nx2NotePoolRange(ranges, 0x1000, 0x200, 5) == 0);
    CHECK(ranges[0].begin == 0x1000);
    CHECK(ranges[0].end == 0x1200);
    CHECK(ranges[0].packet == 5);

    // A new range evicts the slot with the oldest packet.
    CHECK(Nx2NotePoolRange(ranges, 0x4000, 0x100, 6) == 1);
    CHECK(ranges[1].begin == 0x4000);
    CHECK(ranges[1].end == 0x4100);
    CHECK(ranges[1].packet == 6);

    // The same range reuses its slot and takes the new packet.
    CHECK(Nx2NotePoolRange(ranges, 0x1000, 0x200, 7) == 0);
    CHECK(ranges[0].packet == 7);

    // Empty slots hold packet 0, so two more ranges fill slots 2 and 3.
    CHECK(Nx2NotePoolRange(ranges, 0x8000, 0x40, 8) == 2);
    CHECK(ranges[2].begin == 0x8000);
    CHECK(ranges[2].end == 0x8040);
    CHECK(ranges[2].packet == 8);
    CHECK(Nx2NotePoolRange(ranges, 0x9000, 0x40, 9) == 3);
    CHECK(ranges[3].begin == 0x9000);
    CHECK(ranges[3].packet == 9);

    // All slots hold a packet: a new range evicts the slot with the oldest packet (6).
    CHECK(Nx2NotePoolRange(ranges, 0xa000, 0x40, 10) == 1);
    CHECK(ranges[1].begin == 0xa000);
    CHECK(ranges[1].end == 0xa040);
    CHECK(ranges[1].packet == 10);
}

// EDEN_NX2_PORT_NOTE_POOLS_FAST (#38): the fast path bumps both slots' packets and leaves the
// ranges as they were; a miss leaves the ranges untouched and falls back to the slow path.
TEST_CASE("The NotePools fast path bumps the cached slots without a range walk",
          "[video_core][nx2_port_note_pools]") {
    using VideoCommon::Nx2NotePoolsCache;
    using VideoCommon::Nx2NotePoolsFast;
    using VideoCommon::Nx2NotePoolRange;
    using VideoCommon::Nx2PoolRangeSlots;
    using VideoCommon::Nx2PoolRange;
    std::array<Nx2PoolRange, Nx2PoolRangeSlots> ranges{};
    Nx2NotePoolsCache cache;
    cache.tic = 0x1000;
    cache.tic_size = 0x200;
    cache.tsc = 0x4000;
    cache.tsc_size = 0x100;
    cache.tic_slot = Nx2NotePoolRange(ranges, cache.tic, cache.tic_size, 5);
    cache.tsc_slot = Nx2NotePoolRange(ranges, cache.tsc, cache.tsc_size, 6);
    REQUIRE(cache.tic_slot == 0);
    REQUIRE(cache.tsc_slot == 1);

    CHECK(Nx2NotePoolsFast(ranges, cache, 0x1000, 0x200, 0x4000, 0x100, 9));
    CHECK(ranges[0].begin == 0x1000);
    CHECK(ranges[0].end == 0x1200);
    CHECK(ranges[0].packet == 9);
    CHECK(ranges[1].begin == 0x4000);
    CHECK(ranges[1].end == 0x4100);
    CHECK(ranges[1].packet == 9);

    // A changed range misses: the fast path modifies nothing.
    CHECK_FALSE(Nx2NotePoolsFast(ranges, cache, 0x1000, 0x200, 0x4000, 0x200, 10));
    CHECK(ranges[0].packet == 9);
    CHECK(ranges[1].packet == 9);
    CHECK(ranges[1].end == 0x4100);

    // A cache slot for an empty range is skipped.
    Nx2NotePoolsCache empty;
    CHECK(Nx2NotePoolsFast(ranges, empty, 0, 0, 0, 0, 11));
    CHECK(ranges[0].packet == 9);
}
