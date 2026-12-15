// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_back_idle_batch.h"
#include "video_core/nx2_constant_buffer_match.h"
#include "video_core/nx2_inline_collect.h"
#include "video_core/nx2_port_switches.h"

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

} // namespace

// EDEN_NX2_PORT_BACK_IDLE_BATCH (#154): the rest of Lichii b3a4dd6cf4 (PR 3190). Off, the back
// checks for an idle hook request after every entry and every spin; on, every 16 entries, once
// after a batch, and every 32 spins.
TEST_CASE("EDEN_NX2_PORT_BACK_IDLE_BATCH is off by default and read at start",
          "[video_core][nx2_port_3190]") {
    using namespace VideoCore::PortSwitches;
    unsetenv("EDEN_NX2_PORT_BACK_IDLE_BATCH");
    ReadSwitch();
    REQUIRE_FALSE(BackIdleBatch());
    setenv("EDEN_NX2_PORT_BACK_IDLE_BATCH", "1", 1);
    ReadSwitch();
    REQUIRE(BackIdleBatch());
    unsetenv("EDEN_NX2_PORT_BACK_IDLE_BATCH");
    ReadSwitch();
    REQUIRE_FALSE(BackIdleBatch());
}

TEST_CASE("EDEN_NX2_PORT_BACK_IDLE_BATCH batches the back's idle hook checks",
          "[video_core][nx2_port_3190]") {
    using namespace VideoCore::PortSwitches;
    unsetenv("EDEN_NX2_PORT_BACK_IDLE_BATCH");
    ReadSwitch();
    const bool off = BackIdleBatch();
    REQUIRE_FALSE(off);
    // Off: the hook request is seen after every entry and every spin, and never checked after
    // the batch because the loop check already saw it.
    CHECK(VideoCommon::Nx2BackIdleHookCheckDue(off, 1));
    CHECK(VideoCommon::Nx2BackIdleHookCheckWhileSpinning(off, 1));
    CHECK_FALSE(VideoCommon::Nx2BackRunsIdleHookAfterBatch(off, true, true));

    const ScopedEnvSwitch armed{"EDEN_NX2_PORT_BACK_IDLE_BATCH"};
    const bool on = BackIdleBatch();
    REQUIRE(on);
    CHECK_FALSE(VideoCommon::Nx2BackIdleHookCheckDue(on, 1));
    CHECK(VideoCommon::Nx2BackIdleHookCheckDue(on, 16));
    CHECK(VideoCommon::Nx2BackIdleHookCheckDue(on, 32));
    CHECK_FALSE(VideoCommon::Nx2BackIdleHookCheckWhileSpinning(on, 31));
    CHECK(VideoCommon::Nx2BackIdleHookCheckWhileSpinning(on, 0));
    CHECK(VideoCommon::Nx2BackIdleHookCheckWhileSpinning(on, 32));
    CHECK(VideoCommon::Nx2BackRunsIdleHookAfterBatch(on, true, true));
    CHECK_FALSE(VideoCommon::Nx2BackRunsIdleHookAfterBatch(on, false, true));
    CHECK_FALSE(VideoCommon::Nx2BackRunsIdleHookAfterBatch(on, true, false));
}

// EDEN_NX2_PORT_INLINE_COLLECT (#154): an inline upload on the back opens its arena collector
// only in the paths that touch the buffer cache. The lock-free path without verification leaves
// the collector closed.
TEST_CASE("EDEN_NX2_PORT_INLINE_COLLECT is off by default and read at start",
          "[video_core][nx2_port_3190]") {
    using namespace VideoCore::PortSwitches;
    unsetenv("EDEN_NX2_PORT_INLINE_COLLECT");
    ReadSwitch();
    REQUIRE_FALSE(InlineCollect());
    setenv("EDEN_NX2_PORT_INLINE_COLLECT", "1", 1);
    ReadSwitch();
    REQUIRE(InlineCollect());
    unsetenv("EDEN_NX2_PORT_INLINE_COLLECT");
    ReadSwitch();
    REQUIRE_FALSE(InlineCollect());
}

TEST_CASE("EDEN_NX2_PORT_INLINE_COLLECT opens the collector only in buffer-cache paths",
          "[video_core][nx2_port_3190]") {
    using namespace VideoCore::PortSwitches;
    unsetenv("EDEN_NX2_PORT_INLINE_COLLECT");
    ReadSwitch();
    CHECK_FALSE(VideoCommon::Nx2InlineCollects(InlineCollect(), true, false, false));

    const ScopedEnvSwitch armed{"EDEN_NX2_PORT_INLINE_COLLECT"};
    const bool on = InlineCollect();
    REQUIRE(on);
    // No arena pointer from the caller, or the lock-free path without verification: no collector.
    CHECK_FALSE(VideoCommon::Nx2InlineCollects(on, false, true, true));
    CHECK_FALSE(VideoCommon::Nx2InlineCollects(on, true, true, false));
    // Verified lock-free and locked paths both record into the arena.
    CHECK(VideoCommon::Nx2InlineCollects(on, true, true, true));
    CHECK(VideoCommon::Nx2InlineCollects(on, true, false, false));
    CHECK(VideoCommon::Nx2InlineCollects(on, true, false, true));
}

// EDEN_NX2_PORT_CB_SAME_PAGE (#154): a constant buffer write inside one cached device page
// compares against that page. Up to 64 bytes compare a word at a time; any other length falls
// back to the byte compare.
TEST_CASE("EDEN_NX2_PORT_CB_SAME_PAGE is off by default and read at start",
          "[video_core][nx2_port_3190]") {
    using namespace VideoCore::PortSwitches;
    unsetenv("EDEN_NX2_PORT_CB_SAME_PAGE");
    ReadSwitch();
    REQUIRE_FALSE(CbSamePage());
    setenv("EDEN_NX2_PORT_CB_SAME_PAGE", "1", 1);
    ReadSwitch();
    REQUIRE(CbSamePage());
    unsetenv("EDEN_NX2_PORT_CB_SAME_PAGE");
    ReadSwitch();
    REQUIRE_FALSE(CbSamePage());
}

TEST_CASE("EDEN_NX2_PORT_CB_SAME_PAGE matches a single cached page like the device memory manager",
          "[video_core][nx2_port_3190]") {
    const ScopedEnvSwitch armed{"EDEN_NX2_PORT_CB_SAME_PAGE"};
    REQUIRE(VideoCore::PortSwitches::CbSamePage());
    alignas(8) std::array<u8, 128> cached{};
    alignas(8) std::array<u8, 128> data{};
    for (u32 i = 0; i < 128; ++i) {
        cached[i] = data[i] = static_cast<u8>(i * 7 + 3);
    }
    // Up to 64 bytes: a word compare, equal or with one differing word.
    CHECK(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 16));
    data[7] ^= 0x40;
    CHECK_FALSE(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 16));
    data[7] ^= 0x40;
    CHECK(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 64));
    data[63] ^= 1;
    CHECK_FALSE(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 64));
    data[63] ^= 1;
    // A length that is not a whole number of words falls back to the byte compare.
    CHECK(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 3));
    data[2] ^= 1;
    CHECK_FALSE(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 3));
    data[2] ^= 1;
    // More than 64 bytes falls back to the byte compare.
    CHECK(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 65));
    data[64] ^= 1;
    CHECK_FALSE(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 65));
    data[64] ^= 1;
    // An empty write matches.
    CHECK(VideoCommon::Nx2ConstantBufferMatches(cached.data(), data.data(), 0));
}
