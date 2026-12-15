// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_stream_ring.h"

namespace {
struct TickPoolStub {
    u64 tick = 1;
    std::vector<u64> extended;

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return tick;
    }
    void ExtendTick(u64 from_tick) noexcept {
        extended.push_back(from_tick);
    }
};
} // namespace

// #131: the draw and dispatch paths extend the ticks of allocations made before a mid-configure flush.
TEST_CASE("StreamTickExtension: extends from the tick recorded before configure when on",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, true};
        pool.tick = 2; // a scheduler flush during configure advances the tick
    }
    REQUIRE(pool.extended == std::vector<u64>{1});
}

TEST_CASE("StreamTickExtension: does not extend when the switch is off",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, false};
        pool.tick = 2;
    }
    REQUIRE(pool.extended.empty());
}
