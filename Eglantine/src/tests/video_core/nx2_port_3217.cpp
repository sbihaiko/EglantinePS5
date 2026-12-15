// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/buffer_cache/command_arena.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_render_follower.h"

namespace {

/// Arms one switch the way a user does, through the environment and the central switch read, and
/// puts both back when the case ends, even after a failed requirement: a switch read is
/// process-wide, so a case that leaves it set changes the next case.
class ScopedEnvSwitch {
public:
    explicit ScopedEnvSwitch(const char* name_) : name{name_} {
        if (const char* const previous = std::getenv(name);
            previous != nullptr) {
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

void PlayUntilStop(VideoCommon::Nx2RenderFollower& follower) {
    while (follower.PlayNext() != VideoCommon::Nx2RenderFollower::Kind::Stop) {
    }
}

} // namespace

// EDEN_NX2_PORT_ARENA_FAST, EDEN_NX2_PORT_GPU_TLB, EDEN_NX2_PORT_SSBO_PAGE,
// EDEN_NX2_PORT_CLEAN_UPLOAD, EDEN_NX2_PORT_FOLLOWER_FREED and EDEN_NX2_PORT_BACK_WAIT_ONCE
// (#156): the arena clock, the GPU page TLB and the memos of Lichii 6e429eb4c3 (PR 3217). Each
// is off by default and read from the environment at start.
TEST_CASE("The PR 3217 port switches are off by default and read at start",
          "[video_core][nx2_port_3217]") {
    using namespace VideoCore::PortSwitches;
    struct SwitchCase {
        const char* name;
        bool (*read)() noexcept;
    };
    const SwitchCase switches[] = {
        {"EDEN_NX2_PORT_ARENA_FAST", &ArenaFast},
        {"EDEN_NX2_PORT_GPU_TLB", &GpuTlb},
        {"EDEN_NX2_PORT_SSBO_PAGE", &SsboPage},
        {"EDEN_NX2_PORT_CLEAN_UPLOAD", &CleanUpload},
        {"EDEN_NX2_PORT_FOLLOWER_FREED", &FollowerFreed},
        {"EDEN_NX2_PORT_BACK_WAIT_ONCE", &BackWaitOnce},
    };
    for (const SwitchCase& sw : switches) {
        INFO(sw.name);
        unsetenv(sw.name);
        ReadSwitch();
        CHECK_FALSE(sw.read());
        setenv(sw.name, "1", 1);
        ReadSwitch();
        CHECK(sw.read());
        setenv(sw.name, "0", 1);
        ReadSwitch();
        CHECK_FALSE(sw.read());
        unsetenv(sw.name);
        ReadSwitch();
        CHECK_FALSE(sw.read());
    }
}

// EDEN_NX2_PORT_ARENA_FAST (#156): ArenaClock::Mapped and TickAt serve the cached mapped cursor
// and its tick without a second acquire, with the same window clamp as TickOf.
TEST_CASE("Arena clock Mapped and TickAt agree with TickOf", "[video_core][nx2_port_3217]") {
    VideoCommon::ArenaClock clock;
    CHECK(clock.Mapped() == 0);
    const u64 first = clock.Now();
    clock.Map(first, 5);
    CHECK(clock.Mapped() == first);
    CHECK(clock.TickAt(first, clock.Mapped()) == 5);
    // A stamp older than the window reads the oldest tick kept, which is never older.
    for (u64 i = 0; i < VideoCommon::ArenaClock::Window * 2; ++i) {
        clock.Map(6 + i / 100);
    }
    const u64 last = clock.Mapped();
    CHECK(last > first + VideoCommon::ArenaClock::Window);
    CHECK(clock.TickAt(first, last) == clock.TickOf(first));
    CHECK(clock.TickAt(last, last) == clock.TickOf(last));
}

// EDEN_NX2_PORT_BACK_WAIT_ONCE (#156): the back hands ring space back once for a wait target the
// front asks for, not on every entry at or past it.
TEST_CASE("The wait-once handback notifies each front wait target once",
          "[video_core][gpu_split][nx2_port_3217]") {
    using VideoCore::PortSwitches::BackWaitOnce;
    unsetenv("EDEN_NX2_PORT_BACK_WAIT_ONCE");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(BackWaitOnce());
    constexpr u64 never = ~u64{0};
    constexpr u64 wait_target = u64{1} << 20;
    // Off, every entry at or past the target hands back, as the base rule does.
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(false, 100, 164, 0, 100, never));
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(false, 200, 264, 0, 100, 100));
    // On, the first entry at or past the target hands back and records the target.
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(true, 100, 164, 0, 100, never));
    // The next entries at or past that same target wait for the 4096-word stride instead.
    CHECK_FALSE(VideoCommon::Nx2BackHandsBackRingSpace(true, 120, 164, 0, 100, 100));
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(true, 4096, 4160, 0, 100, 100));
    // A new target from the front hands back at once again once an entry reaches it.
    CHECK_FALSE(VideoCommon::Nx2BackHandsBackRingSpace(true, 100, 164, 0, 200, 100));
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(true, 250, 264, 0, 200, 100));
    // Caught up: the batch ends here, and the path after the loop stores the final position.
    CHECK_FALSE(VideoCommon::Nx2BackHandsBackRingSpace(true, 4160, 4160, 0, wait_target, never));
}

// EDEN_NX2_PORT_FOLLOWER_FREED (#156): with the cached freed count, Reserve still waits for room
// across ring wraps and keeps every packet in order.
TEST_CASE("Render follower keeps order across wraps with EDEN_NX2_PORT_FOLLOWER_FREED",
          "[video_core][nx2_port_3217]") {
    using VideoCommon::Nx2RenderFollower;
    unsetenv("EDEN_NX2_PORT_FOLLOWER_FREED");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::FollowerFreed());
    const ScopedEnvSwitch armed{"EDEN_NX2_PORT_FOLLOWER_FREED"};
    REQUIRE(VideoCore::PortSwitches::FollowerFreed());
    Nx2RenderFollower follower{std::chrono::microseconds{5}, true, 4096};
    std::vector<u64> played;
    played.reserve(600);
    struct Small {
        std::vector<u64>* out;
        u64 sequence;
        void operator()() const {
            out->push_back(sequence);
        }
    };
    struct Large {
        std::vector<u64>* out;
        u64 sequence;
        std::array<u64, 40> words;
        void operator()() const {
            out->push_back(sequence);
        }
    };
    std::jthread render{[&] { PlayUntilStop(follower); }};
    for (u64 sequence = 0; sequence < 600; ++sequence) {
        if (sequence % 5 == 2) {
            follower.Post(sequence, Large{&played, sequence, {}});
        } else {
            follower.Post(sequence, Small{&played, sequence});
        }
    }
    follower.Stop();
    render.join();
    REQUIRE(played.size() == 600);
    for (u64 sequence = 0; sequence < played.size(); ++sequence) {
        CHECK(played[sequence] == sequence);
    }
    CHECK(follower.OutOfOrder() == 0);
    CHECK(follower.Wraps() > 0);
}
