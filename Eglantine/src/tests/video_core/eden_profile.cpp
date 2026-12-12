// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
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

/// The two switches as the test found them, put back when the test ends.
struct SavedSwitches {
    bool enabled{VideoCommon::EdenProfile::g_enabled};
    bool plain{VideoCommon::EdenProfile::g_plain_path};
    ~SavedSwitches() {
        VideoCommon::EdenProfile::g_enabled = enabled;
        VideoCommon::EdenProfile::g_plain_path = plain;
    }
};

std::optional<std::string> ReadEnv(const char* name) {
    const char* const value = std::getenv(name);
    if (value == nullptr) {
        return std::nullopt;
    }
    return std::string{value};
}

void RestoreEnv(const char* name, const std::optional<std::string>& value) {
    if (value) {
        setenv(name, value->c_str(), 1);
    } else {
        unsetenv(name);
    }
}

void SetEnv(const char* name, const char* value) {
    if (value != nullptr) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
}

/// An environment value put back when the test ends.
struct SavedEnv {
    const char* name;
    std::optional<std::string> value;
    SavedEnv(const char* name_, std::optional<std::string> value_)
        : name{name_}, value{value_} {}
    ~SavedEnv() {
        RestoreEnv(name, value);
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

TEST_CASE("EDEN_PROFILE alone turns the plain-path notes on", "[video_core][eden_profile]") {
    using VideoCommon::EdenProfile::PlainPathEnabledFrom;
    // The switch off: the plain path notes nothing, whatever its own override says.
    CHECK_FALSE(PlainPathEnabledFrom(nullptr, nullptr));
    CHECK_FALSE(PlainPathEnabledFrom("0", nullptr));
    CHECK_FALSE(PlainPathEnabledFrom("0", "1"));
    // The switch on, with no override: the plain path notes, so the owner's EDEN_PROFILE=1 works.
    CHECK(PlainPathEnabledFrom("1", nullptr));
    CHECK(PlainPathEnabledFrom("1", ""));
    CHECK(PlainPathEnabledFrom("1", "1"));
    // The override turns the plain-path notes off without turning the profiler off.
    CHECK_FALSE(PlainPathEnabledFrom("1", "0"));
}

TEST_CASE("ReadSwitch takes the plain-path decision from PlainPathEnabledFrom",
          "[video_core][eden_profile]") {
    using VideoCommon::EdenProfile::Enabled;
    using VideoCommon::EdenProfile::PlainPathEnabled;
    using VideoCommon::EdenProfile::PlainPathEnabledFrom;
    using VideoCommon::EdenProfile::ReadSwitch;

    const SavedEnv saved_profile{"EDEN_PROFILE", ReadEnv("EDEN_PROFILE")};
    const SavedEnv saved_plain{"EDEN_PROFILE_PLAIN_PATH", ReadEnv("EDEN_PROFILE_PLAIN_PATH")};
    const SavedSwitches saved_switches;
    const struct Case {
        const char* profile;
        const char* plain;
    } cases[] = {
        {nullptr, nullptr}, {"0", nullptr}, {"0", "1"}, {"1", nullptr},
        {"1", ""},          {"1", "1"},     {"1", "0"},
    };
    for (const Case& c : cases) {
        SetEnv("EDEN_PROFILE", c.profile);
        SetEnv("EDEN_PROFILE_PLAIN_PATH", c.plain);
        ReadSwitch();
        // The binary's decision and the tested helper must be the same decision.
        CHECK(Enabled() == (c.profile != nullptr && c.profile[0] != '0'));
        CHECK(PlainPathEnabled() == PlainPathEnabledFrom(c.profile, c.plain));
    }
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
