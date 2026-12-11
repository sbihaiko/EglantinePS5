// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2_drain_stamp.h"

namespace {

using TimePoint = std::chrono::steady_clock::time_point;

/// The test's clock. The drain moves it, so a back slower than the 1 ms valve is exact.
TimePoint g_now{};

struct SlowBack {
    using time_point = TimePoint;
    static time_point now() {
        return g_now;
    }
};

} // Anonymous namespace

TEST_CASE("A drain slower than 1 ms opens the valve once when the stamp is taken at its end",
          "[video_core][drain_stamp]") {
    using VideoCommon::Nx2DrainStamp::Poll;
    const bool previous = VideoCommon::Nx2DrainStamp::g_after;
    SCOPE_EXIT { VideoCommon::Nx2DrainStamp::g_after = previous; };
    VideoCommon::Nx2DrainStamp::g_after = true;
    g_now = TimePoint{} + std::chrono::seconds{10};
    TimePoint last = g_now - std::chrono::milliseconds{5};
    int drains = 0;
    const auto drain = [&] {
        ++drains;
        g_now += std::chrono::milliseconds{3}; // The back's drain and fences take 3 ms
        return false;
    };
    for (int poll = 0; poll < 4; ++poll) {
        const auto result = Poll<SlowBack>(last, g_now, drain);
        CHECK(result.drained == (poll == 0));
        CHECK_FALSE(result.resumed);
    }
    // One drain for the four polls: every poll after it comes less than 1 ms after it ended.
    CHECK(drains == 1);
}

TEST_CASE("With the switch off the valve starts its window at the poll, a drain on each poll",
          "[video_core][drain_stamp]") {
    using VideoCommon::Nx2DrainStamp::Poll;
    const bool previous = VideoCommon::Nx2DrainStamp::g_after;
    SCOPE_EXIT { VideoCommon::Nx2DrainStamp::g_after = previous; };
    VideoCommon::Nx2DrainStamp::g_after = false;
    g_now = TimePoint{} + std::chrono::seconds{20};
    TimePoint last = g_now - std::chrono::milliseconds{5};
    int drains = 0;
    const auto drain = [&] {
        ++drains;
        g_now += std::chrono::milliseconds{3};
        return true;
    };
    for (int poll = 0; poll < 4; ++poll) {
        const auto result = Poll<SlowBack>(last, g_now, drain);
        CHECK(result.drained);
        CHECK(result.resumed);
    }
    // The stamp is the poll's time, before the drain: each 3 ms drain leaves the valve open.
    CHECK(drains == 4);
}

TEST_CASE("The after-drain stamp ships by default and the switch can restore the old one",
          "[video_core][drain_stamp]") {
    using VideoCommon::Nx2DrainStamp::AfterFromValue;
    // Lichii e08c0b3120 is taken (#75): an unset switch selects the stamp at the end of the drain
    // and its fences. EDEN_NX2_DRAIN_STAMP_AFTER=0 keeps the port's old stamp for the console A/B
    // of #49. The value parser is pure, so this case reads no environment.
    CHECK(AfterFromValue(nullptr));
    CHECK(AfterFromValue("1"));
    CHECK_FALSE(AfterFromValue("0"));
}

TEST_CASE("A shut valve runs no drain and reports the acquire as not resumed",
          "[video_core][drain_stamp]") {
    using VideoCommon::Nx2DrainStamp::Poll;
    g_now = TimePoint{} + std::chrono::seconds{30};
    TimePoint last = g_now - std::chrono::microseconds{999};
    int drains = 0;
    const auto result = Poll<SlowBack>(last, g_now, [&] {
        ++drains;
        return true;
    });
    CHECK_FALSE(result.drained);
    CHECK_FALSE(result.resumed);
    CHECK(drains == 0);
}
