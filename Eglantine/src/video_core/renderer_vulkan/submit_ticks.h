// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>

#include "common/common_types.h"

namespace Vulkan {

/// Submit ticks of the scheduler. A tick is allocated before its submit is recorded, and the
/// submit is dispatched to the worker queue later.
class SubmitTicks {
public:
    /// The scheduler allocated `tick` for a submission.
    void Allocate(u64 tick) noexcept {
        allocated.store(tick + 1, std::memory_order_release);
    }

    /// The submission for `tick` reached the worker queue.
    void Dispatch(u64 tick) noexcept {
        dispatched.store(tick + 1, std::memory_order_release);
    }

    /// Whether `tick` was allocated, before its submit is dispatched.
    [[nodiscard]] bool IsAllocated(u64 tick) const noexcept {
        return tick < allocated.load(std::memory_order_acquire);
    }

    /// Whether the submission for `tick` reached the worker queue.
    [[nodiscard]] bool IsDispatched(u64 tick) const noexcept {
        return tick < dispatched.load(std::memory_order_acquire);
    }

private:
    std::atomic<u64> allocated{1};
    std::atomic<u64> dispatched{1};
};

} // namespace Vulkan
