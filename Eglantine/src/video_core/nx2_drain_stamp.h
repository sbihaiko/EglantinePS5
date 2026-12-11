// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cstdlib>

/// SPEC 29 (#49, #75): the 1 ms valve of a suspended acquire's drain (PantACRO4life's valve,
/// b837e742c4, ported with #3197). The valve opens 1 ms after its window started. The port
/// started the window at the poll that drained; the taken fix (#75, Lichii e08c0b3120) starts it
/// when the drain and its fences end, so a back slower than 1 ms no longer drains on every poll.
/// EDEN_NX2_DRAIN_STAMP_AFTER=0 keeps the port's stamp, for the console A/B of #49.
namespace VideoCommon::Nx2DrainStamp {

inline bool g_after{true};

/// The switch's value: unset and 1 select the after-drain stamp, 0 the port's old stamp.
[[nodiscard]] inline bool AfterFromValue(const char* value) noexcept {
    return value == nullptr || value[0] != '0';
}

/// Called by VideoCore::CreateGPU, once. A test sets g_after directly.
inline void ReadSwitch() {
    g_after = AfterFromValue(std::getenv("EDEN_NX2_DRAIN_STAMP_AFTER"));
}

[[nodiscard]] inline bool After() noexcept {
    return g_after;
}

struct PollResult {
    bool drained; ///< The valve was open: the drain ran
    bool resumed; ///< The drain's result: the acquire may resume
};

/// Polls the valve at `now`, keeping the window's start in `last`. When the window is shut the
/// drain does not run and `drained` is false. When it is open, `drain` runs the drain and its
/// fences and returns whether the acquire may resume; with the switch off the window starts at
/// `now`, and with it on at the clock's reading when `drain` returned. `Clock` lets a test move
/// the time the drain takes.
template <typename Clock = std::chrono::steady_clock, typename Drain>
PollResult Poll(typename Clock::time_point& last, typename Clock::time_point now,
                const Drain& drain) {
    if (now - last < std::chrono::milliseconds{1}) {
        return {false, false};
    }
    if (!g_after) {
        last = now;
    }
    const bool resumed = drain();
    if (g_after) {
        last = Clock::now();
    }
    return {true, resumed};
}

} // namespace VideoCommon::Nx2DrainStamp
