// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <latch>
#include <mutex>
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

// A back-thread guest read waits for a posted payload write on the same page, and never joins
// while the back holds a watched cache lock (the AB/BA deadlock against GPURender's
// FenceManager::SignalOrdering, Lichii 3c46311fd0 and 6fd277e6b3).
TEST_CASE("A back read waits for a posted payload write on its page",
          "[video_core][gpu_split]") {
    auto& split = VideoCommon::GpuSplit::Get();
    REQUIRE_FALSE(split.Active());
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();

    const bool ampere = Tegra::g_nx2_ampere.exchange(true);
    // EDEN_NX2_RENDER_PAYLOAD_GUARD is off by default: arm it the way a user does, through the
    // environment and the central switch read, and restore both afterwards.
    const char* const prev_guard = std::getenv("EDEN_NX2_RENDER_PAYLOAD_GUARD");
    const std::optional<std::string> prev_guard_value =
        prev_guard != nullptr ? std::optional<std::string>{prev_guard} : std::nullopt;
    const char* const prev_order = std::getenv("EDEN_NX2_RENDER_LOCK_ORDER");
    const std::optional<std::string> prev_order_value =
        prev_order != nullptr ? std::optional<std::string>{prev_order} : std::nullopt;
    const char* const prev_page_tag = std::getenv("EDEN_NX2_PAYLOAD_PAGE_TAG");
    const std::optional<std::string> prev_page_tag_value =
        prev_page_tag != nullptr ? std::optional<std::string>{prev_page_tag} : std::nullopt;
    setenv("EDEN_NX2_RENDER_PAYLOAD_GUARD", "1", 1);
    unsetenv("EDEN_NX2_RENDER_LOCK_ORDER");
    setenv("EDEN_NX2_PAYLOAD_PAGE_TAG", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::PayloadGuard());
    REQUIRE_FALSE(VideoCore::PortSwitches::RenderLockOrder());
    REQUIRE(VideoCore::PortSwitches::PayloadPageTag());
    const auto backend = Settings::values.renderer_backend.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    split.ConfigureRenderFollower(true, true, true);
    split.MaybeStart(system);
    SCOPE_EXIT {
        split.WatchRenderLocks({nullptr, nullptr});
        split.Stop();
        split.ConfigureRenderFollower(false, false, false);
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere.store(ampere);
        if (prev_guard_value) {
            setenv("EDEN_NX2_RENDER_PAYLOAD_GUARD", prev_guard_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_RENDER_PAYLOAD_GUARD");
        }
        if (prev_order_value) {
            setenv("EDEN_NX2_RENDER_LOCK_ORDER", prev_order_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_RENDER_LOCK_ORDER");
        }
        if (prev_page_tag_value) {
            setenv("EDEN_NX2_PAYLOAD_PAGE_TAG", prev_page_tag_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PAYLOAD_PAGE_TAG");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };
    REQUIRE(split.Active());

    // Two device pages: the posted payload write covers the first one only.
    constexpr u64 payload_page = 0x101000;
    constexpr u64 other_page = 0x102000;
    constexpr u64 word = sizeof(u32);
    std::latch posted{1};
    std::latch release{1};
    std::atomic<bool> played{false};
    bool other_page_played = true;
    bool alias_page_played = true;
    bool payload_page_played = false;
    split.Run([&] {
        split.NotePendingPayloadWrite(payload_page, word);
        split.PostOp(VideoCommon::GpuSplit::PostedOp::PayloadWrite, [&] {
            posted.count_down();
            release.wait();
            played.store(true, std::memory_order_release);
        });
        posted.wait();
        // A read of another page returns while GPURender is parked in the posted write.
        split.GuardPendingPayload(other_page, word);
        other_page_played = played.load(std::memory_order_acquire);
        // A page 16 MiB past the payload page maps to the same payload slot but is a different
        // device page: with page tags on, it must not wait on the posted write (Lichii 3c46311fd0).
        split.GuardPendingPayload(payload_page + (4096ULL << 12), word);
        alias_page_played = played.load(std::memory_order_acquire);
        release.count_down();
        // A read of the page the posted write covers returns after it played.
        split.GuardPendingPayload(payload_page, word);
        payload_page_played = played.load(std::memory_order_acquire);
    });
    CHECK_FALSE(other_page_played);
    CHECK_FALSE(alias_page_played);
    CHECK(payload_page_played);

    // EDEN_NX2_RENDER_LOCK_ORDER=1: a guard under a watched cache lock does not join GPURender,
    // which may be waiting for that same lock in FenceManager::SignalOrdering.
    setenv("EDEN_NX2_RENDER_LOCK_ORDER", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::RenderLockOrder());
    Common::SpinRecursiveMutex watched_lock;
    split.WatchRenderLocks({&watched_lock, nullptr});
    constexpr u64 locked_page = 0x103000;
    std::latch posted_locked{1};
    std::atomic<bool> release_locked{false};
    std::atomic<bool> watchdog_released{false};
    // If the guard joins, GPURender's packet cannot finish on its own: the watchdog releases it
    // after a bound well past the join, so the test reports the join instead of hanging.
    std::thread watchdog{[&] {
        for (int i = 0; i < 2000; ++i) {
            if (release_locked.load(std::memory_order_acquire)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        watchdog_released.store(true, std::memory_order_release);
        release_locked.store(true, std::memory_order_release);
    }};
    bool returned_without_join = false;
    split.Run([&] {
        split.NotePendingPayloadWrite(locked_page, word);
        split.PostOp(VideoCommon::GpuSplit::PostedOp::PayloadWrite, [&] {
            posted_locked.count_down();
            while (!release_locked.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
        });
        posted_locked.wait();
        {
            // The back holds the watched lock and guards the page the packet covers.
            std::scoped_lock lk{watched_lock};
            split.GuardPendingPayload(locked_page, word);
            returned_without_join = !watchdog_released.load(std::memory_order_acquire);
        }
        release_locked.store(true, std::memory_order_release);
    });
    watchdog.join();
    CHECK(returned_without_join);
}
