// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cstdlib>
#include <utility>

#include "common/common_types.h"
#include "common/logging.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan::OomSkip {

enum class Kind : u8 { Draw };

struct Counts {
    u32 draws = 0;
};

/// EDEN_DRAW_OOM_SKIP=0 turns the skip off. A device memory failure then propagates as before.
[[nodiscard]] inline bool Enabled() noexcept {
    const char* const value = std::getenv("EDEN_DRAW_OOM_SKIP");
    return value == nullptr || value[0] != '0';
}

/// Counts the skips of one window. A window with skips logs one line when it closes.
/// Error is the exception a failed allocation throws; it must have GetResult(). Production code
/// uses vk::Exception. A host test passes a stand-in, because vk::Exception's vtable lives in
/// vulkan_wrapper.cpp, which video_core_tests does not link.
template <typename Error>
class BasicWindow {
public:
    using Clock = std::chrono::steady_clock;

    explicit BasicWindow(bool enabled_) noexcept : enabled{enabled_} {}

    /// Runs fn. A device memory failure skips the work, counts it, and returns false.
    template <typename Fn>
    bool Run(Kind kind, Fn&& fn) {
        if (!enabled) {
            fn();
            return true;
        }
        try {
            fn();
            return true;
        } catch (const Error& e) {
            if (e.GetResult() != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
                throw;
            }
        }
        Note(kind, Clock::now());
        return false;
    }

    /// Counts one skip at `now`. A skip past the window's end closes the window first. The first
    /// skip of a window logs at once.
    void Note(Kind kind, Clock::time_point now) {
        if (!open) {
            Open(now);
        } else if (now - start >= WindowLength) {
            Close();
            Open(now);
        }
        if (kind == Kind::Draw) {
            ++pending.draws;
            if (!logged && pending.draws == 1) {
                Print();
                logged = true;
            }
        }
    }

    /// Closes a window whose five seconds passed by `now` (the frame tick), so a burst with no
    /// later skip still logs its total.
    void Flush(Clock::time_point now) noexcept {
        if (open && now - start >= WindowLength) {
            Close();
        }
    }

    [[nodiscard]] Counts Pending() const noexcept {
        return pending;
    }

private:
    static constexpr Clock::duration WindowLength = std::chrono::seconds{5};

    void Open(Clock::time_point now) noexcept {
        open = true;
        start = now;
        pending = {};
        logged = false;
    }

    void Close() noexcept {
        // The first skip already logged draws=1; close only adds a total when it counts more.
        if (pending.draws > 1 || (pending.draws == 1 && !logged)) {
            Print();
        }
        pending = {};
        open = false;
        logged = false;
    }

    void Print() const {
        if (pending.draws == 0) {
            return;
        }
        LOG_WARNING(Render_Vulkan, "EDEN_OOM_SKIP draws={}", pending.draws);
    }

    bool enabled;
    bool open = false;
    bool logged = false;
    Clock::time_point start{};
    Counts pending{};
};

using Window = BasicWindow<Vulkan::vk::Exception>;

/// Runs a rasterizer draw preparation inside its skip window. RasterizerVulkan::PrepareDraw
/// calls this, so a host test exercises the same entry point the console draw path uses.
template <typename WindowType, typename Fn>
bool RunDraw(WindowType& window, Fn&& fn) {
    return window.Run(Kind::Draw, std::forward<Fn>(fn));
}

/// The GpuSplit unlend of a draw. A device memory failure skips the draw and does not lend it.
/// Lend runs only when the unlend did not take the draw.
template <typename WindowType, typename TryUnlend, typename Lend>
void DrawUnlendOrLend(WindowType& window, TryUnlend&& try_unlend, Lend&& lend) {
    bool unlent = false;
    const bool ran = window.Run(Kind::Draw, [&] { unlent = try_unlend(); });
    if (!ran || unlent) return;
    lend();
}

} // namespace Vulkan::OomSkip
