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
    if (done()) {
        return true;
    }
    slice();
    return done();
}

} // namespace VideoCommon::Nx2SplitWait
