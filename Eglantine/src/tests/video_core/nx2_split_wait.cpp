// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/gpu_split.h"
#include "video_core/nx2_split_wait.h"

using namespace std::chrono_literals;
using VideoCommon::Nx2SplitWait::WaitFor;

namespace VideoCommon {

/// The front wait's private surface: the tests drive it without a GPU or a back thread.
struct GpuSplitFrontWaitTestAccess {
    static void SetBackRunning(GpuSplit& split, bool running) {
        split.back_running.store(running, std::memory_order_release);
    }
    /// One SleepForBack for a target the back never reaches, or until the back goes away.
    static void WaitForBack(GpuSplit& split, u64 target, DrainSite site) {
        split.SleepForBack(target, false, false, site);
    }
};

} // namespace VideoCommon

using Access = VideoCommon::GpuSplitFrontWaitTestAccess;

/// The front wait's trace sink: every line it wrote, in the order it wrote them.
struct FrontTraceLog {
    std::mutex mutex;
    std::vector<std::string> lines;

    static void Sink(void* user, const char* line) {
        auto* const log = static_cast<FrontTraceLog*>(user);
        std::lock_guard lock{log->mutex};
        log->lines.emplace_back(line);
    }

    [[nodiscard]] std::vector<std::string> All() {
        std::lock_guard lock{mutex};
        return lines;
    }
};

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
    // edit that ties the slice to the trace fails here. A secondary check: the tests below drive
    // the traced branch itself, with a sink that stands in for the switch.
    STATIC_REQUIRE(VideoCommon::GpuSplit::FrontWaitSlice() == std::chrono::milliseconds{10});
}

TEST_CASE("The traced front wait names itself once per second", "[video_core][gpu_split]") {
    // Issue #90: the trace cadence is measured on the clock, never on the slice. A stepped clock
    // runs 10 ms and 7 ms slices through the same 2.5 s: both name the wait at about 1 s and 2 s,
    // so a slice length that leaks into the cadence fails here.
    using std::chrono::steady_clock;
    struct Run {
        bool reached{};
        int slices{};
        int checks{};
        std::vector<long long> traced_ms;
    };
    const auto run = [](std::chrono::milliseconds step) {
        Run out;
        steady_clock::time_point time{};
        const auto done = [&] {
            ++out.checks;
            return time - steady_clock::time_point{} >= std::chrono::milliseconds{2500};
        };
        const auto slice = [&] {
            time += step;
            ++out.slices;
        };
        const auto now = [&time] { return time; };
        const auto trace = [&] {
            out.traced_ms.push_back(
                std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch())
                    .count());
        };
        out.reached = VideoCommon::Nx2SplitWait::WaitForTraced(done, slice, now,
                                                              std::chrono::seconds{1}, trace);
        return out;
    };

    for (const auto step : {std::chrono::milliseconds{10}, std::chrono::milliseconds{7}}) {
        CAPTURE(step.count());
        const auto out = run(step);
        REQUIRE(out.reached);
        // The wait re-read its predicate after every slice: once before it and once after it.
        CHECK(out.checks == 2 * out.slices);
        REQUIRE(out.traced_ms.size() == 2);
        CHECK(out.traced_ms[0] >= 1000);
        CHECK(out.traced_ms[0] <= 1000 + step.count());
        CHECK(out.traced_ms[1] >= 2000);
        CHECK(out.traced_ms[1] <= 2000 + step.count());
    }
}

TEST_CASE("The traced front wait re-reads its predicate every slice", "[video_core][gpu_split]") {
    // Issue #90: with the trace on, the wait still wakes on FrontWaitSlice(). The back goes away
    // 150 ms into the wait and nothing notifies the waiter, so the wait must return within a few
    // slices. A traced branch that slept one second returns about then and fails here.
    VideoCommon::GpuSplit split;
    FrontTraceLog log;
    split.SetTraceSink(&FrontTraceLog::Sink, &log);
    Access::SetBackRunning(split, true);
    std::thread back{[&split] {
        std::this_thread::sleep_for(150ms);
        Access::SetBackRunning(split, false);
    }};
    const auto start = std::chrono::steady_clock::now();
    Access::WaitForBack(split, 1, VideoCommon::DrainSite::Acquire);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    back.join();
    split.SetTraceSink(nullptr, nullptr);
    CHECK(elapsed >= 140ms);
    CHECK(elapsed < 500ms);
}

TEST_CASE("The front wait trace keeps its fields and its one-second cadence",
          "[video_core][gpu_split]") {
    // Issue #90: the trace on keeps the wait on FrontWaitSlice(), and the wait names itself about
    // once per second with every field of #61 in the order it had. The back goes away 1.2 s in,
    // so the wait writes one line and returns.
    VideoCommon::GpuSplit split;
    FrontTraceLog log;
    split.SetTraceSink(&FrontTraceLog::Sink, &log);
    Access::SetBackRunning(split, true);
    std::thread back{[&split] {
        std::this_thread::sleep_for(1200ms);
        Access::SetBackRunning(split, false);
    }};
    Access::WaitForBack(split, 1, VideoCommon::DrainSite::Acquire);
    back.join();
    split.SetTraceSink(nullptr, nullptr);

    const auto lines = log.All();
    REQUIRE_FALSE(lines.empty());
    // One line for about one second of waiting; a second is allowed if the run stalled.
    CHECK(lines.size() <= 2);
    const std::string& line = lines.front();

    // Every field of #61, in the order it had: a rename or a reorder fails here. The values are
    // the split's at the sample (quiet is read after the back may have gone away, so not pinned).
    size_t at = 0;
    const auto ordered = [&](const char* field) {
        const size_t found = line.find(field, at);
        if (found == std::string::npos) {
            return false;
        }
        at = found + std::strlen(field);
        return true;
    };
    CHECK(ordered("EDEN_NX2_FOLLOWER_TRACE "));
    CHECK(ordered("side=front "));
    CHECK(ordered("wait=drain "));
    CHECK(ordered("site=acquire "));
    CHECK(ordered("target=1 "));
    CHECK(ordered("write=0 "));
    CHECK(ordered("consumed=0 "));
    CHECK(ordered("played=0 "));
    CHECK(ordered("engine=0 "));
    CHECK(ordered("idle=0 "));
    CHECK(ordered("quiet="));
    // back_at starts at the sentinel ~u64{0} on a split the back never ran: its name, not its
    // value, is what #61 fixes.
    CHECK(ordered("back_at="));
    CHECK(ordered("pushed=0 "));
    CHECK(ordered("fplayed=0 "));
    CHECK(ordered("ms="));

    // The line names the wait about one second in, never at the slice rate.
    const auto ms_at = line.find("ms=");
    REQUIRE(ms_at != std::string::npos);
    const long long ms = std::stoll(line.substr(ms_at + 3));
    CHECK(ms >= 950);
    CHECK(ms <= 2000);
}
