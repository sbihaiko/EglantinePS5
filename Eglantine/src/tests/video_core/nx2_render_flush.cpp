// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2.h"
#include "video_core/nx2_port_switches.h"

namespace {

/// Counts the flush requests GPURender serves (the rasterizer's hook is a FlushDeferred).
void CountFlush(void* argument) {
    static_cast<std::atomic<u32>*>(argument)->fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// Issue #97: with EDEN_NX2_RENDER_OWNS the follower holds the scheduler, so a thread that does not
// hold it asks the holder to submit what it deferred (Scheduler::WaitSubmitted ->
// GpuSplit::RequestIdleHook). Without EDEN_NX2_PORT_PHASE12 the request went only to the back's
// idle hook, which a back waiting in WaitSubmitted cannot run: GPURender slept, the deferred
// submit never landed, and no frame was presented. The request must reach GPURender whenever it
// serves the flush, not only under the port's phase 12.
TEST_CASE("GPURender serves the flush request a deferred submit waits for",
          "[video_core][gpu_split][render_flush]") {
    auto& split = VideoCommon::GpuSplit::Get();
    REQUIRE_FALSE(split.Active());
    // The split GpuSplit::MaybeStart reads once at start decides this case: EDEN_NX2_RENDER_FOLLOWER
    // (or the render_thread setting) starts GPURender, and EDEN_NX2_RENDER_OWNS gives it the
    // scheduler. The release gate sets both for this case (release.yml); a host that turns either
    // off skips it.
    if (!VideoCommon::GpuSplit::RenderThreadOn()) {
        SKIP("the case needs EDEN_NX2_RENDER_FOLLOWER=1 (or the render_thread setting)");
    }
    if (!VideoCommon::GpuSplit::RenderSwitch("EDEN_NX2_RENDER_OWNS")) {
        SKIP("the case needs EDEN_NX2_RENDER_OWNS=1");
    }
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    const bool ampere = Tegra::g_nx2_ampere.exchange(true);
    const auto backend = Settings::values.renderer_backend.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    // The gate runs this case with EDEN_NX2_PORT_PHASE12 unset, as the console runs it: the
    // follower's ownership alone must route the request to GPURender.
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::Phase12());
    std::atomic<u32> flushes{};
    // Bound before the split starts, as the rasterizer binds it at renderer creation.
    split.ConfigureRenderFollower(true, false, true);
    split.SetRenderFlushHook(CountFlush, &flushes);
    split.MaybeStart(system);
    SCOPE_EXIT {
        // Before the stop: the render thread may run the hook while it plays the stop packet.
        split.SetRenderFlushHook(nullptr, nullptr);
        split.Stop();
        split.ConfigureRenderFollower(false, false, false);
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere.store(ampere);
    };
    REQUIRE(split.Active());
    REQUIRE(split.RenderFollowerRunning());

    const auto bound = [] { return std::chrono::steady_clock::now() + std::chrono::seconds{5}; };
    // GPURender runs the hook before it parks with nothing to play.
    auto deadline = bound();
    while (flushes.load(std::memory_order_relaxed) == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    REQUIRE(flushes.load(std::memory_order_relaxed) != 0);
    // A parked GPURender must run the hook for the request, not for its park: the count must rise
    // after the request and no other thread may serve it.
    const u32 before = flushes.load(std::memory_order_relaxed);
    split.RequestIdleHook();
    deadline = bound();
    while (flushes.load(std::memory_order_relaxed) == before &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    CHECK(flushes.load(std::memory_order_relaxed) > before);
}
