// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

} // namespace

// Issue #61: the front's fetch waits for the back's consumed position to reach the last sync's
// target, a map entry's end. The back maps, posts the entry's rasterizer half to GPURender, and
// keeps the buffer half; while that half waits, the back stays inside the entry and the batch
// never stores the entry's end. The front then waits for a map the back already made. Rule (c):
// the back publishes the map's entry end as consumed when it posts the half, before it runs the
// rest of the entry, so the front's drain returns while the back is parked.
TEST_CASE("A map's posted half consumes the entry before the back parks",
          "[video_core][gpu_split][map_consume]") {
    auto& split = VideoCommon::GpuSplit::Get();
    REQUIRE_FALSE(split.Active());
    if (const char* const owns = std::getenv("EDEN_NX2_RENDER_OWNS");
        owns != nullptr && owns[0] == '0') {
        SKIP("the map's posted rasterizer half needs EDEN_NX2_RENDER_OWNS=1");
    }
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    const bool ampere = Tegra::g_nx2_ampere.exchange(true);
    const auto backend = Settings::values.renderer_backend.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    // A render thread with a follower and no Vulkan device: GPURender plays the posted call, and
    // the caches stay the back's (no arena), as the host build has them.
    split.ConfigureRenderFollower(true, false, true);
    split.MaybeStart(system);

    const auto gate = std::make_unique<Gate>();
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
    // which here waits. The back does not reach the entry's end while the front's drain runs.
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

    // GPURender must hold the half and the back must sit inside the entry before the drain
    // starts: the entry is the one the front's target names.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while ((!gate->back_parked.load() || !gate->in_half.load()) &&
           std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    if (!gate->back_parked.load() || !gate->in_half.load()) {
        open_gate();
        std::fputs("The back did not park inside the map entry in 5 s\n", stderr);
        std::abort();
    }
    REQUIRE(gate->posted.load());

    // The front's list fetch, on its own thread as the GPU thread has it. A drain that never
    // returns is the console's stall, so the test bounds it and ends the run instead of waiting
    // for the CI's timeout.
    std::promise<void> drained;
    auto drain_done = drained.get_future();
    std::jthread front{[&] {
        split.WaitForSyncedWriters();
        drained.set_value();
    }};
    const bool returned_while_parked =
        drain_done.wait_for(std::chrono::milliseconds{1000}) == std::future_status::ready;
    const bool still_parked = !gate->back_done.load(std::memory_order_seq_cst);
    const bool half_in_play = gate->in_half.load(std::memory_order_seq_cst);
    open_gate();
    if (drain_done.wait_for(std::chrono::seconds{5}) != std::future_status::ready) {
        std::fputs("The list drain did not return after the map entry ended\n", stderr);
        std::abort();
    }
    front.join();
    CHECK(returned_while_parked);
    CHECK(still_parked);
    CHECK(half_in_play);
}
