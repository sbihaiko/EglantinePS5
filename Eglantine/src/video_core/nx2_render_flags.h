// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// (EglantinePS5) Issue #217: with EDEN_NX2_RENDER_FOLLOWER=1 and EDEN_NX2_RENDER_OWNS=1 GPURender
// owns the scheduler, so a deferred scheduler flush runs on GPURender outside a lent call. The
// flush invalidates the next command buffer's dynamic state (depth test, depth write, depth
// compare, depth bias, viewports and scissor among it) on the channel's engine dirty flags, while
// the back writes those same flags with plain read-modify-write state-block stores. One store of
// the back drops the invalidation bits: the next draw records stale depth state and the textures
// z-fight. Hold keeps those bits off the shared flags until the back is parked or done writing.
// Pure glue, so the host check in src/tests/video_core/nx2_render_flags.cpp runs the same logic.

#pragma once

#include <atomic>
#include <mutex>

#include "video_core/engines/maxwell_3d.h"

namespace VideoCommon::Nx2RenderFlags {

using Flags = Tegra::Engines::Maxwell3D::DirtyState::Flags;

/// Whether a command-buffer invalidation would write flags the back is running on: GPURender
/// outside a lent call, with the follower owning the scheduler and the channel's engine flags
/// bound. Inside a lent call the back is parked; on the view's flags the back never writes.
[[nodiscard]] inline bool SharedOnRender(bool engine_flags, bool render_thread, bool render_owns,
                                         bool render_lent) noexcept {
    return engine_flags && render_thread && render_owns && !render_lent;
}

/// The invalidation bits of a new command buffer while the back runs on the engine flags, and the
/// bits GPURender's view needs for its next unlent draw.
class Hold {
public:
    /// GPURender outside a lent call: writes `bits` into `target` when not shared, holds them for
    /// a safe point when shared. Returns whether the bits were held.
    bool Invalidate(Flags& target, const Flags& bits, bool shared) {
        if (!shared) {
            target |= bits;
            return false;
        }
        std::lock_guard lock{mutex};
        held |= bits;
        pending.store(true, std::memory_order_release);
        return true;
    }
    /// Any thread with `target` safe to write (back at the start of a draw or clear, or GPURender
    /// inside a lent call with the back parked): merges the held bits. Returns whether any were.
    bool Merge(Flags& target) {
        if (!pending.load(std::memory_order_acquire)) {
            return false;
        }
        std::lock_guard lock{mutex};
        if (!pending.load(std::memory_order_relaxed)) {
            return false;
        }
        target |= held;
        held.reset();
        pending.store(false, std::memory_order_relaxed);
        return true;
    }
    /// GPURender: a shared invalidation also dirties the view's forwarded flags for its next draw.
    void HoldView(const Flags& bits) {
        view |= bits;
    }
    /// GPURender: puts the held view bits masked by `forwarded` into `view_flags`. Returns whether
    /// any were put.
    bool ApplyView(Flags& view_flags, const Flags& forwarded) {
        if (view.none()) {
            return false;
        }
        view_flags |= view & forwarded;
        view.reset();
        return true;
    }
    /// Whether bits held for the engine flags wait for a safe point.
    [[nodiscard]] bool Pending() const noexcept {
        return pending.load(std::memory_order_acquire);
    }
    /// Whether bits held for the view wait for an unlent draw or clear.
    [[nodiscard]] bool ViewPending() const noexcept {
        return view.any();
    }

private:
    Flags held{};
    Flags view{};
    std::mutex mutex;
    std::atomic<bool> pending{false};
};

} // namespace VideoCommon::Nx2RenderFlags
