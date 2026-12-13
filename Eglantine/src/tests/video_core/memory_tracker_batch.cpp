// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/buffer_cache/memory_tracker_base.h"
#include "video_core/nx2_port_switches.h"

namespace {

class FakeDeviceTracker {
public:
    void UpdatePagesCachedCount(DAddr addr, size_t size, s32 delta) {
        calls.emplace_back(addr, size, delta);
    }

    void UpdatePagesCachedBatch(std::span<const std::pair<DAddr, size_t>> ranges, s32 delta) {
        for (const auto& [addr, size] : ranges) {
            calls.emplace_back(addr, size, delta);
        }
    }

    std::vector<std::tuple<DAddr, u64, int>> calls;
};

using Tracker = VideoCommon::MemoryTrackerBase<FakeDeviceTracker>;

constexpr u64 PAGE = 4096;
constexpr u64 WORD = PAGE * 64;
constexpr u64 MANAGER = 4ULL << 20;
constexpr DAddr BASE = 16 * MANAGER;

// EDEN_NX2_PORT_PERF_CACHES is a process-wide switch: set it for one test and put it back.
class ScopedPerfCaches {
public:
    explicit ScopedPerfCaches(bool on)
        : previous{VideoCore::PortSwitches::g_perf_caches.exchange(on)} {}
    ~ScopedPerfCaches() {
        VideoCore::PortSwitches::g_perf_caches.store(previous);
    }
    ScopedPerfCaches(const ScopedPerfCaches&) = delete;
    ScopedPerfCaches& operator=(const ScopedPerfCaches&) = delete;

private:
    bool previous;
};

/// The bytes the tracker was told it now tracks, whichever call carried them.
u64 TrackedBytes(const std::vector<std::tuple<DAddr, u64, int>>& calls) {
    u64 total = 0;
    for (const auto& call : calls) {
        REQUIRE(std::get<2>(call) == 1);
        total += std::get<1>(call);
    }
    return total;
}

} // Anonymous namespace

TEST_CASE("MemoryTracker: every untracked page of an upload reaches the tracker", "[video_core]") {
    // One walk over a manager boundary. With EDEN_NX2_PORT_PERF_CACHES on, ForEachUploadRange
    // hands the tracker one batch for both managers; off, each manager applies its own ranges.
    // Both must record the same bytes: a page the walk untracked owes the tracker its count.
    const auto walk = [](bool perf_caches, bool dirty) {
        FakeDeviceTracker tracker;
        auto memory_tracker = std::make_unique<Tracker>(tracker);
        {
            const ScopedPerfCaches scoped{perf_caches};
            const auto upload = [](u64, u64) {};
            if (dirty) {
                memory_tracker->ForEachDirtyUploadRange(BASE + 2 * MANAGER - 2 * WORD, 4 * WORD,
                                                        upload);
            } else {
                memory_tracker->ForEachUploadRange(BASE + 2 * MANAGER - 2 * WORD, 4 * WORD, upload);
            }
        }
        return tracker.calls;
    };
    for (const bool dirty : {false, true}) {
        const auto off = walk(false, dirty);
        const auto on = walk(true, dirty);
        REQUIRE_FALSE(off.empty());
        REQUIRE(TrackedBytes(on) == TrackedBytes(off));
    }
    // The switch-on walk reports the pages it tracked; a second walk over them untracks none and
    // records nothing more.
    FakeDeviceTracker tracker;
    auto memory_tracker = std::make_unique<Tracker>(tracker);
    const ScopedPerfCaches scoped{true};
    REQUIRE(memory_tracker->ForEachUploadRange(BASE + 2 * MANAGER - 2 * WORD, 4 * WORD,
                                               [](u64, u64) {}));
    const u64 first = TrackedBytes(tracker.calls);
    REQUIRE_FALSE(memory_tracker->ForEachUploadRange(BASE + 2 * MANAGER - 2 * WORD, 4 * WORD,
                                                     [](u64, u64) {}));
    REQUIRE(TrackedBytes(tracker.calls) == first);
}
