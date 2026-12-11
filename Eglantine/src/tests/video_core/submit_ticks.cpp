// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/submit_ticks.h"

TEST_CASE("A waiter on another thread waits for dispatch, not for allocation",
          "[video_core][submit_owner]") {
    Vulkan::SubmitTicks ticks;
    constexpr u64 tick = 1;
    ticks.Allocate(tick);

    std::atomic<bool> returned{};
    std::atomic<bool> timed_out{};
    std::thread waiter{[&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!ticks.IsDispatched(tick)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                return;
            }
            std::this_thread::yield();
        }
        returned = true;
    }};

    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    const bool returned_before_dispatch = returned.load();
    ticks.Dispatch(tick);
    waiter.join();

    REQUIRE_FALSE(returned_before_dispatch);
    REQUIRE_FALSE(timed_out.load());
    REQUIRE(returned.load());
}
