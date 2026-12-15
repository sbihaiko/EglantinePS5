// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>

#include "common/common_types.h"
#include "common/logging.h"

namespace VideoCommon {

/// EDEN_NX2_FRONT_SKIP_SAME=1: counts the register writes the split front dropped because the
/// register already held the value. A window with drops logs one line when it closes.
class FrontSkipSameWindow {
public:
    using Clock = std::chrono::steady_clock;

    struct Counts {
        u64 dropped = 0;
    };

    /// Counts `dropped` dropped writes at `now`. A drop past the window's end closes the window
    /// first.
    void Note(Clock::time_point now, u64 dropped = 1) {
        if (!open) {
            open = true;
            start = now;
        } else if (now - start >= WindowLength) {
            Print();
            pending = {};
            start = now;
        }
        pending.dropped += dropped;
    }

    [[nodiscard]] Counts Pending() const noexcept {
        return pending;
    }

private:
    static constexpr Clock::duration WindowLength = std::chrono::seconds{5};

    void Print() const {
        if (pending.dropped == 0) {
            return;
        }
        LOG_INFO(HW_GPU, "EDEN_FRONT_SKIP_SAME dropped={}", pending.dropped);
    }

    bool open = false;
    Clock::time_point start{};
    Counts pending{};
};

} // namespace VideoCommon
