// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>

/// SPEC (#87): a wait on the other half of the GPU split re-checks its predicate after every
/// slice of its wait. A notification that never comes, or that raced the waiter's registration,
/// then costs one slice of the frame rather than the frame. The wait reads the same state the
/// notifier writes before it wakes the waiter, so a slice that finds the predicate true ends the
/// wait on the state, not on the notification.
namespace VideoCommon::Nx2SplitWait {

/// Runs `slice` until `done` holds, and returns whether `done` held. `slice` may block, and it
/// may return with `done` still false: the wait then runs it again. `done` must be cheap and must
/// read the state the notifier writes before it wakes the waiter.
template <typename Done, typename Slice>
[[nodiscard]] bool WaitFor(const Done& done, const Slice& slice) {
    while (!done()) {
        slice();
    }
    return true;
}

/// Runs `slice` until `done` holds, as WaitFor does, and calls `trace` when `now()` passes each
/// `period`. The period is measured on `now`, never on the slices: how long one slice blocks
/// never changes how often the wait names itself, and how often it names itself never changes
/// the slice (issue #90). `now` and `trace` are the caller's, so a host test pins the cadence on
/// a clock it steps itself.
template <typename Done, typename Slice, typename Now, typename Trace>
[[nodiscard]] bool WaitForTraced(const Done& done, const Slice& slice, const Now& now,
                                 std::chrono::nanoseconds period, const Trace& trace) {
    auto next = now() + period;
    while (!done()) {
        slice();
        if (done()) {
            break;
        }
        const auto at = now();
        if (at >= next) {
            next = at + period;
            trace();
        }
    }
    return true;
}

} // namespace VideoCommon::Nx2SplitWait
