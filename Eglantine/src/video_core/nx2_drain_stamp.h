// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cstdlib>

/// SPEC 29 (#49): the 1 ms valve of a suspended acquire's drain (PantACRO4life's valve,
/// b837e742c4, ported with #3197). The valve opens 1 ms after its window started. The port
/// started the window at the poll that drained; EDEN_NX2_DRAIN_STAMP_AFTER=1 starts it when the
/// drain and its fences end (Lichii e08c0b3120), so a back slower than 1 ms no longer drains on
/// every poll. Unset or 0 keeps the port's stamp, for an A/B on the console.
namespace VideoCommon::Nx2DrainStamp {

inline bool g_after{};

/// Called by VideoCore::CreateGPU, once. A test sets g_after directly.
inline void ReadSwitch() {
    const char* const value = std::getenv("EDEN_NX2_DRAIN_STAMP_AFTER");
    g_after = value != nullptr && value[0] == '1';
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
/// fences and returns whether the acquire may resume; with the switch unset the window starts at
/// `now`, and with it set at the clock's reading when `drain` returned. `Clock` lets a test move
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
