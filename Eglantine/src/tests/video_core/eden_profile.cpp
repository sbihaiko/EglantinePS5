// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/eden_profile.h"

namespace {

using VideoCommon::EdenProfile::Profiler;
using VideoCommon::EdenProfile::Site;

/// The test's clock, in nanoseconds. A span is exact because the test moves it.
u64 g_now_ns = 0;

struct FakeClock {
    [[nodiscard]] static u64 now() noexcept {
        return g_now_ns;
    }
};

std::vector<std::string> g_lines;

void Collect(void*, const char* line) {
    g_lines.emplace_back(line);
}

/// EDEN_PROFILE on for one test. The switch is off by default, so a test turns it on itself.
struct SwitchOn {
    SwitchOn() {
        VideoCommon::EdenProfile::g_enabled = true;
    }
    ~SwitchOn() {
        VideoCommon::EdenProfile::g_enabled = false;
    }
};

} // Anonymous namespace

TEST_CASE("The profile line carries each phase's total, call count and longest call",
          "[video_core][eden_profile]") {
    SwitchOn on;
    g_now_ns = 0;
    g_lines.clear();
    Profiler<FakeClock> profiler{Collect, nullptr};
    // 0..4 ms: the first texture cache lock.
    profiler.Enter(Site::TextureCacheLock);
    g_now_ns = 4'000'000;
    profiler.Leave();
    // 5..7 ms: the pipeline configure.
    g_now_ns = 5'000'000;
    profiler.Enter(Site::PipelineConfigure);
    g_now_ns = 7'000'000;
    profiler.Leave();
    // 8..11 ms: a second, shorter texture cache lock.
    g_now_ns = 8'000'000;
    profiler.Enter(Site::TextureCacheLock);
    g_now_ns = 11'000'000;
    profiler.Leave();
    // The window is younger than one second: no line yet.
    g_now_ns = 999'000'000;
    CHECK_FALSE(profiler.Report());
    CHECK(g_lines.empty());
    // One second after the window started: one line, its fields in a fixed order.
    g_now_ns = 1'500'000'000;
    CHECK(profiler.Report());
    REQUIRE(g_lines.size() == 1);
    CHECK(g_lines[0] ==
          "EDEN_PROFILE now window_ms=1500.000 packet-play_ms=0.000 packet-play_calls=0 "
          "flush-work_ms=0.000 flush-work_calls=0 texture-cache-lock_ms=7.000 "
          "texture-cache-lock_calls=2 pipeline-configure_ms=2.000 pipeline-configure_calls=1 "
          "dynamic-state_ms=0.000 dynamic-state_calls=0 query-cache_ms=0.000 query-cache_calls=0 "
          "scheduler-record_ms=0.000 scheduler-record_calls=0 dispatch-play_ms=0.000 "
          "dispatch-play_calls=0 longest_ms=4.000 longest_phase=texture-cache-lock");
}

TEST_CASE("A packet body that resumes after a wait is one call", "[video_core][eden_profile]") {
    SwitchOn on;
    g_now_ns = 0;
    g_lines.clear();
    Profiler<FakeClock> profiler{Collect, nullptr};
    profiler.Enter(Site::PacketPlay); // The packet starts
    g_now_ns = 2'000'000;
    profiler.Enter(Site::FlushWork); // 2 ms of packet play before the wait
    g_now_ns = 5'000'000;
    profiler.Enter(Site::PacketPlay); // 3 ms of flush work; the packet body resumes
    g_now_ns = 6'000'000;
    profiler.Leave(); // 1 ms of packet play after the wait
    g_now_ns = 1'200'000'000;
    REQUIRE(profiler.Report());
    REQUIRE(g_lines.size() == 1);
    CHECK(g_lines[0].find(" packet-play_ms=3.000 ") != std::string::npos);
    CHECK(g_lines[0].find(" packet-play_calls=1 ") != std::string::npos);
    CHECK(g_lines[0].find(" flush-work_ms=3.000 ") != std::string::npos);
    CHECK(g_lines[0].find(" flush-work_calls=1 ") != std::string::npos);
    CHECK(g_lines[0].find(" longest_ms=3.000 longest_phase=flush-work") != std::string::npos);
}

TEST_CASE("A phase that outlasts the window reports the whole span when it closes",
          "[video_core][eden_profile]") {
    SwitchOn on;
    g_now_ns = 0;
    g_lines.clear();
    Profiler<FakeClock> profiler{Collect, nullptr};
    // The render thread opens the packet body and does not return from it for five seconds.
    profiler.Enter(Site::PacketPlay);
    g_now_ns = 5'000'000'000;
    // Nothing samples the clock while the span stays open, so no line can print in it: the line
    // comes from a call on the render thread, and the only call comes when the span closes.
    CHECK(g_lines.empty());
    profiler.Leave();
    REQUIRE(g_lines.size() == 1);
    CHECK(g_lines[0].find("EDEN_PROFILE now window_ms=5000.000 ") == 0);
    CHECK(g_lines[0].find(" packet-play_ms=5000.000 ") != std::string::npos);
    CHECK(g_lines[0].find(" packet-play_calls=1 ") != std::string::npos);
    CHECK(g_lines[0].find(" longest_ms=5000.000 longest_phase=packet-play") != std::string::npos);
}

TEST_CASE("With the switch off the profiler emits no line", "[video_core][eden_profile]") {
    VideoCommon::EdenProfile::g_enabled = false;
    g_now_ns = 0;
    g_lines.clear();
    Profiler<FakeClock> profiler{Collect, nullptr};
    profiler.Enter(Site::TextureCacheLock);
    g_now_ns = 5'000'000'000;
    profiler.Leave();
    CHECK_FALSE(profiler.Report());
    CHECK(g_lines.empty());
}
