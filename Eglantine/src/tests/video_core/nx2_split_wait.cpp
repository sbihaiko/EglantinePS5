// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "video_core/gpu_split.h"
#include "video_core/nx2_split_wait.h"

using namespace std::chrono_literals;
using VideoCommon::Nx2SplitWait::WaitFor;

// Issue #87: the front of the GPU split sleeps while it waits for the back's position, and only a
// notification from the back ends that sleep. When the notification never comes, the sleep must
// end on its slice and the wait must read the position again: one slice of the frame, never the
// whole frame. The tests drive the wait without a GPU: the predicate and the slice are theirs.

TEST_CASE("NX2 split wait reads its predicate again when no notify comes", "[video_core]") {
    // The producer sets the state without waking anyone: a lost notification. The slice itself is
    // bounded, so a wait that runs it once returns at once with the predicate still false.
    std::atomic<bool> done{};
    std::thread producer{[&done] {
        std::this_thread::sleep_for(20ms);
        done.store(true, std::memory_order_release);
    }};
    std::mutex mutex;
    std::condition_variable slice_end;
    const auto slice = [&] {
        std::unique_lock lock{mutex};
        slice_end.wait_for(lock, 1ms);
    };
    const auto start = std::chrono::steady_clock::now();
    const bool reached = WaitFor([&done] { return done.load(std::memory_order_acquire); }, slice);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    producer.join();
    REQUIRE(reached);
    CHECK(elapsed < 500ms);
}

TEST_CASE("NX2 split wait ends at once when its predicate holds", "[video_core]") {
    int slices = 0;
    const bool reached = WaitFor([] { return true; }, [&slices] { ++slices; });
    REQUIRE(reached);
    CHECK(slices == 0);
}

TEST_CASE("NX2 split wait ends on the notification it gets", "[video_core]") {
    // The slice blocks until the notifier wakes it, as the split's own wait does: the wait must
    // return through the notification, without waiting out a slice first.
    std::atomic<bool> done{};
    std::mutex mutex;
    std::condition_variable wake;
    std::thread producer{[&] {
        std::this_thread::sleep_for(5ms);
        done.store(true, std::memory_order_release);
        wake.notify_all();
    }};
    const auto slice = [&] {
        std::unique_lock lock{mutex};
        wake.wait(lock, [&done] { return done.load(std::memory_order_acquire); });
    };
    const auto start = std::chrono::steady_clock::now();
    const bool reached = WaitFor([&done] { return done.load(std::memory_order_acquire); }, slice);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    producer.join();
    REQUIRE(reached);
    CHECK(elapsed < 500ms);
}

TEST_CASE("The front wait slice ignores the trace switch", "[video_core][gpu_split]") {
    // Issue #90: EDEN_NX2_FOLLOWER_TRACE=1 names a parked wait once per second. The slice the
    // wait re-reads its predicate on takes no argument, so the switch cannot widen it; a future
    // edit that ties the slice to the trace fails here.
    STATIC_REQUIRE(VideoCommon::GpuSplit::FrontWaitSlice() == std::chrono::milliseconds{10});
}
