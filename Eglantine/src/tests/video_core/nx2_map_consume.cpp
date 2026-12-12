// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2.h"

namespace {

/// What the two holds of the case share: the posted half's gate, and where the back sits.
struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool open{};
    std::atomic<bool> in_half{};
    std::atomic<bool> back_parked{};
    std::atomic<bool> back_done{};
    std::atomic<bool> posted{};
};

/// The map's rasterizer half as GPURender plays it. PostMapRaster copies the argument into the
/// packet, so the call reads the gate's address from that copy.
void HoldHalf(void* payload) {
    Gate* gate = nullptr;
    std::memcpy(&gate, payload, sizeof(gate));
    gate->in_half.store(true, std::memory_order_seq_cst);
    SCOPE_EXIT { gate->in_half.store(false, std::memory_order_seq_cst); };
    std::unique_lock lock{gate->mutex};
    gate->cv.wait(lock, [gate] { return gate->open; });
}

/// A front wait on its own thread with a bound: a wait that never returns fails the case with an
/// assertion instead of ending the runner. The wait's finished signal lives in a shared block
/// that the thread's closure owns by value, so a wait still parked when the case ends can be
/// detached without reading freed state: it touches that block and the split singleton, which
/// live for the process.
class BoundedWait {
public:
    explicit BoundedWait(std::function<void()> wait) {
        auto shared = std::make_shared<State>();
        state = shared;
        thread = std::thread{[shared, wait = std::move(wait)] {
            wait();
            shared->finished.set_value();
        }};
    }

    BoundedWait(const BoundedWait&) = delete;
    BoundedWait& operator=(const BoundedWait&) = delete;

    ~BoundedWait() {
        if (state->finished.wait_for(std::chrono::seconds{0}) == std::future_status::ready) {
            thread.join();
            return;
        }
        // The wait is still parked after the case opened its gate, so the case has failed. Never
        // join here: a stuck wait would hang the runner. The shared block outlives the thread.
        thread.detach();
    }

    [[nodiscard]] bool ReturnedWithin(std::chrono::milliseconds bound) {
        return state->finished.wait_for(bound) == std::future_status::ready;
    }

private:
    struct State {
        std::promise<void> done;
        std::future<void> finished{done.get_future()};
    };
    std::shared_ptr<State> state;
    std::thread thread;
};

} // namespace

// Issue #61: the front's fetch waits for the back's consumed position to reach the last sync's
// target, a map entry's end. The back maps, posts the entry's rasterizer half to GPURender, and
// keeps the buffer half; while that half waits, the back stays inside the entry and the batch
// never stores the entry's end. The front then waits for a map the back already made. Rule (c):
// the back publishes the map's entry end as consumed when it posts the half, before the post, so
// the front's drains return while the back is parked.
TEST_CASE("A map's posted half consumes the entry before the back parks",
          "[video_core][gpu_split][map_consume]") {
    auto& split = VideoCommon::GpuSplit::Get();
    REQUIRE_FALSE(split.Active());
    // The posted map half exists only where the switches GpuSplit::MaybeStart reads once at start
    // allow it: EDEN_NX2_RENDER_FOLLOWER (or the render_thread setting) starts GPURender, and
    // EDEN_NX2_RENDER_OWNS gives it the caches (InMapRaster). The release gate sets both for this
    // case (see the CMakeLists comment); a host that turns either off skips it.
    if (!VideoCommon::GpuSplit::RenderThreadOn()) {
        SKIP("the posted map half needs EDEN_NX2_RENDER_FOLLOWER=1 (or the render_thread setting)");
    }
    if (!VideoCommon::GpuSplit::RenderSwitch("EDEN_NX2_RENDER_OWNS")) {
        SKIP("the posted map half needs EDEN_NX2_RENDER_OWNS=1");
    }
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    const bool ampere = Tegra::g_nx2_ampere.exchange(true);
    const auto backend = Settings::values.renderer_backend.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    // A render thread with a follower and no Vulkan device: GPURender plays the posted call, and
    // the caches stay the back's (no arena), as the host build has them. The host build creates
    // no rasterizer to report the follower's request and support, so the case reports them once
    // the switches above allowed it, as vk_rasterizer does.
    split.ConfigureRenderFollower(true, false, true);
    split.MaybeStart(system);

    auto gate = std::make_unique<Gate>();
    const auto open_gate = [g = gate.get()] {
        {
            std::scoped_lock lock{g->mutex};
            g->open = true;
        }
        g->cv.notify_all();
    };
    // Runs last: the holds read this state only while the split's threads run.
    SCOPE_EXIT { gate.reset(); };
    // Runs first: both holds end before the split joins its threads.
    SCOPE_EXIT {
        open_gate();
        split.Stop();
        split.ConfigureRenderFollower(false, false, false);
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere.store(ampere);
    };
    REQUIRE(split.Active());

    // A map entry: the back maps, posts the rasterizer half, and then keeps the buffer half,
    // which here waits. The back does not reach the entry's end while the front's drains run.
    split.Defer(
        [g = gate.get()] {
            auto& gpu_split = VideoCommon::GpuSplit::Get();
            Gate* const state = g;
            state->posted.store(gpu_split.PostMapRaster(&HoldHalf, &state, sizeof(state)),
                                std::memory_order_seq_cst);
            state->back_parked.store(true, std::memory_order_seq_cst);
            std::unique_lock lock{state->mutex};
            state->cv.wait(lock, [state] { return state->open; });
            state->back_done.store(true, std::memory_order_seq_cst);
        },
        VideoCommon::GpuSplit::MapEntry);
    split.Publish();
    // The front's sync point at the map entry's end: the target its fetch drain waits on.
    split.NoteWriter();
    split.NoteSync();

    // GPURender must hold the half and the back must sit inside the entry before the drains
    // start: the entry is the one the front's target names.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while ((!gate->back_parked.load() || !gate->in_half.load()) &&
           std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    REQUIRE(gate->back_parked.load());
    REQUIRE(gate->in_half.load());
    REQUIRE(gate->posted.load());

    // The map site: the production front drains here after a map entry (gpu_thread.cpp). A drain
    // that never returns is the console's stall, so the case bounds it and reports a failed
    // CHECK instead of hanging the runner.
    BoundedWait map_drain{[&split] { split.Drain(VideoCommon::DrainSite::Map); }};
    const bool map_returned = map_drain.ReturnedWithin(std::chrono::milliseconds{1000});
    const bool map_still_parked = !gate->back_done.load(std::memory_order_seq_cst);
    // The list site: the trace of a5e4cabc holds the front on this same entry end. A front has
    // one waiting thread, so this wait starts only once the map wait returned.
    bool list_returned = false;
    if (map_returned) {
        BoundedWait list_drain{[&split] { split.WaitForSyncedWriters(); }};
        list_returned = list_drain.ReturnedWithin(std::chrono::milliseconds{1000});
    }
    const bool still_parked = !gate->back_done.load(std::memory_order_seq_cst);
    const bool half_in_play = gate->in_half.load(std::memory_order_seq_cst);
    open_gate();
    const bool drained_after = map_drain.ReturnedWithin(std::chrono::seconds{5});
    // The other checks describe the state the map drain must have produced. Stop at the first
    // failure instead of reporting up to five failures that all follow from it.
    REQUIRE(map_returned);
    CHECK(map_still_parked);
    CHECK(list_returned);
    CHECK(still_parked);
    CHECK(half_in_play);
    CHECK(drained_after);
}
