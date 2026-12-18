// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_arena_fast.h"
#include "video_core/nx2_port_switches.h"

namespace {

/// Arms one switch the way a user does, through the environment and the central switch read, and
/// puts both back when the case ends, even after a failed requirement: a switch read is
/// process-wide, so a case that leaves it set changes the next case.
class ScopedEnvSwitch {
public:
    explicit ScopedEnvSwitch(const char* name_) : name{name_} {
        if (const char* const previous = std::getenv(name); previous != nullptr) {
            saved = previous;
        }
        setenv(name, "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ~ScopedEnvSwitch() {
        if (saved) {
            setenv(name, saved->c_str(), 1);
        } else {
            unsetenv(name);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedEnvSwitch(const ScopedEnvSwitch&) = delete;
    ScopedEnvSwitch& operator=(const ScopedEnvSwitch&) = delete;

private:
    const char* name;
    std::optional<std::string> saved;
};

} // namespace

// EDEN_NX2_PORT_ARENA_TICK64 (#38): the 64-stamp arena fast clock window of Lichii cc549b0d15
// (PR 3246). Off by default and read from the environment at start.
TEST_CASE("EDEN_NX2_PORT_ARENA_TICK64 is off by default and read at start",
          "[video_core][nx2_port_arena_tick]") {
    using VideoCore::PortSwitches::ArenaTick64;
    unsetenv("EDEN_NX2_PORT_ARENA_TICK64");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(ArenaTick64());
    setenv("EDEN_NX2_PORT_ARENA_TICK64", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(ArenaTick64());
    setenv("EDEN_NX2_PORT_ARENA_TICK64", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(ArenaTick64());
    unsetenv("EDEN_NX2_PORT_ARENA_TICK64");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(ArenaTick64());
}

// EDEN_NX2_PORT_ARENA_TICK64 (#38): off, the arena fast clock cache holds its mapped cursor and
// known GPU tick for 16 stamps; on, for 64 stamps. GpuTickFast answers the cached tick after a
// refresh.
TEST_CASE("Arena fast cache holds its snapshot for 64 stamps with EDEN_NX2_PORT_ARENA_TICK64",
          "[video_core][nx2_port_arena_tick]") {
    using VideoCommon::ArenaFastCache;
    ArenaFastCache cache;
    CHECK(cache.Mapped() == 0);
    CHECK(cache.GpuTick() == 0);

    // Off: keyed by 16-stamp buckets. A refresh at stamp 17 serves stamps 16 to 31.
    REQUIRE(ArenaFastCache::Key(17, false) == (17 >> 4));
    cache.Refresh(17, false, 100, 40);
    CHECK(cache.Fresh(16, false));
    CHECK(cache.Fresh(31, false));
    CHECK_FALSE(cache.Fresh(15, false));
    CHECK_FALSE(cache.Fresh(32, false));
    CHECK(cache.Mapped() == 100);
    CHECK(cache.GpuTick() == 40);

    // On: keyed by 64-stamp buckets. A refresh at stamp 17 serves stamps 0 to 63.
    REQUIRE(ArenaFastCache::Key(17, true) == (17 >> 6));
    cache.Refresh(17, true, 200, 60);
    CHECK(cache.Fresh(0, true));
    CHECK(cache.Fresh(63, true));
    CHECK_FALSE(cache.Fresh(64, true));
    CHECK(cache.Mapped() == 200);
    CHECK(cache.GpuTick() == 60);

    // The same refresh at a bucket start: 16 stamps wide off, 64 stamps wide on.
    cache.Refresh(16, false, 7, 3);
    CHECK(cache.Fresh(17, false));
    CHECK_FALSE(cache.Fresh(32, false));
    cache.Refresh(16, true, 7, 3);
    CHECK(cache.Fresh(17, true));
    CHECK(cache.Fresh(63, true));
    CHECK_FALSE(cache.Fresh(64, true));

    // The switch is read through the central switch read and changes the window width.
    unsetenv("EDEN_NX2_PORT_ARENA_TICK64");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::ArenaTick64());
    const ScopedEnvSwitch armed{"EDEN_NX2_PORT_ARENA_TICK64"};
    REQUIRE(VideoCore::PortSwitches::ArenaTick64());
    cache.Refresh(64, VideoCore::PortSwitches::ArenaTick64(), 9, 5);
    CHECK(cache.Fresh(127, true));
    CHECK_FALSE(cache.Fresh(128, true));
    CHECK(cache.Mapped() == 9);
    CHECK(cache.GpuTick() == 5);
}
