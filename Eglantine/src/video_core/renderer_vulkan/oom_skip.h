// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cstdlib>

#include "common/common_types.h"
#include "common/logging.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan::OomSkip {

enum class Kind : u8 { Draw, Upload };

struct Counts {
    u32 draws = 0;
    u32 uploads = 0;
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

    /// Counts one skip at `now`. A skip past the window's end closes the window first.
    void Note(Kind kind, Clock::time_point now) {
        if (!open) {
            open = true;
            start = now;
        } else if (now - start >= WindowLength) {
            Print();
            pending = {};
            start = now;
        }
        if (kind == Kind::Draw) {
            ++pending.draws;
        } else {
            ++pending.uploads;
        }
    }

    [[nodiscard]] Counts Pending() const noexcept {
        return pending;
    }

private:
    static constexpr Clock::duration WindowLength = std::chrono::seconds{5};

    void Print() const {
        if (pending.draws == 0 && pending.uploads == 0) {
            return;
        }
        LOG_WARNING(Render_Vulkan, "EDEN_OOM_SKIP draws={} uploads={}", pending.draws,
                    pending.uploads);
    }

    bool enabled;
    bool open = false;
    Clock::time_point start{};
    Counts pending{};
};

using Window = BasicWindow<Vulkan::vk::Exception>;

} // namespace Vulkan::OomSkip
