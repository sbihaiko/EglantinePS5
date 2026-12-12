// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/spin_recursive_mutex.h"
#include "core/core.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2.h"
#include "video_core/nx2_port_switches.h"

TEST_CASE("A back join for GPURender under a watched cache lock is reported",
          "[video_core][gpu_split]") {
    auto& split = VideoCommon::GpuSplit::Get();
    REQUIRE_FALSE(split.Active());
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();

    const bool ampere = Tegra::g_nx2_ampere.exchange(true);
    // EDEN_NX2_RENDER_LOCK_PARK_VERIFY is off by default: arm it the way a user does, through the
    // environment and the central switch read, and assert the parsed value.
    const char* const prev_env = std::getenv("EDEN_NX2_RENDER_LOCK_PARK_VERIFY");
    const std::optional<std::string> prev_env_value =
        prev_env != nullptr ? std::optional<std::string>{prev_env} : std::nullopt;
    setenv("EDEN_NX2_RENDER_LOCK_PARK_VERIFY", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::RenderLockParkVerify());
    const auto backend = Settings::values.renderer_backend.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    split.ConfigureRenderFollower(true, true, true);
    split.MaybeStart(system);
    Common::SpinRecursiveMutex cache_lock;
    split.WatchRenderLocks({&cache_lock, nullptr});
    SCOPE_EXIT {
        split.WatchRenderLocks({nullptr, nullptr});
        split.Stop();
        split.ConfigureRenderFollower(false, false, false);
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere.store(ampere);
        if (prev_env_value) {
            setenv("EDEN_NX2_RENDER_LOCK_PARK_VERIFY", prev_env_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_RENDER_LOCK_PARK_VERIFY");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };
    REQUIRE(split.Active());

    std::atomic<bool> play_allowed{false};
    u64 before{};
    split.Run([&] {
        // A packet GPURender is still playing keeps the join below pending.
        split.PostOp(VideoCommon::GpuSplit::PostedOp::FlushCommands, [&play_allowed] {
            while (!play_allowed.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
        });
        // Hold the packet past the join below, so the join finds GPURender busy.
        std::thread gate{[&play_allowed] {
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            play_allowed.store(true, std::memory_order_release);
        }};
        before = split.RenderLockParks();
        {
            // A join for GPURender while holding a watched cache lock must be reported: a lend
            // in this state is the AB/BA deadlock against GPURender's SignalOrdering().
            std::scoped_lock lk{cache_lock};
            split.WaitRender();
        }
        gate.join();
        CHECK(split.RenderLockParks() == before + 1);
    });
    // The packet has played: a join with nothing pending returns and reports nothing.
    split.Run([&] {
        split.WaitRender();
        CHECK(split.RenderLockParks() == before + 1);
    });
}
