// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>

#include "common/common_types.h"

namespace VideoCommon {

/// Inputs of one DMA pusher command header checked for direct front macro dispatch.
struct Nx2FrontMacroRun {
    u32 method{};
    u32 count{};
    std::size_t index{};
    std::size_t size{};
    u32 semaphore_watch{};
    bool split_front_macros{};
    bool maxwell3d{};
    bool native_turing{};
    bool mme_capture{};
    bool pending_acquire{};
};

/// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH=1 (Lichii cc549b0d15, PR 3246): shared precondition of the
/// direct front macro dispatch. The batch must fit in the command list in size arithmetic, no
/// pending acquire, semaphore watch or MME capture may be active, the subchannel must be Maxwell3D,
/// and the macro engine must be native Turing.
[[nodiscard]] constexpr bool Nx2FrontMacroDirect(const Nx2FrontMacroRun& run) noexcept {
    return run.split_front_macros && run.index < run.size &&
           static_cast<std::size_t>(run.count) <= run.size - run.index - 1 &&
           !run.pending_acquire && run.semaphore_watch == 0 && !run.mme_capture &&
           run.maxwell3d && run.native_turing;
}

/// True when an increasing command header hands its whole argument batch to the 3D front macro
/// engine. Arguments run upward from a non-puller method and stay below the macro registers.
[[nodiscard]] constexpr bool Nx2FrontMacroDispatchIncreasing(const Nx2FrontMacroRun& run,
                                                             u32 non_puller_methods,
                                                             u32 macro_registers_start) noexcept {
    return run.count != 0 && run.method >= non_puller_methods &&
           u64{run.method} + u64{run.count} <= u64{macro_registers_start} &&
           Nx2FrontMacroDirect(run);
}

/// Nx2FrontMacroDispatchNonIncreasing accepts only methods below macro_registers_start: a
/// non-increasing header at or above the macro register range falls back to the normal path.
[[nodiscard]] constexpr bool Nx2FrontMacroDispatchNonIncreasing(const Nx2FrontMacroRun& run,
                                                                u32 non_puller_methods,
                                                                u32 macro_registers_start) noexcept {
    return run.count != 0 && run.method >= non_puller_methods &&
           run.method < macro_registers_start && Nx2FrontMacroDirect(run);
}

/// True when an inline command header hands its single inline argument to the 3D front macro
/// engine. Inline headers carry no argument batch, so count must be zero.
[[nodiscard]] constexpr bool Nx2FrontMacroDispatchInline(const Nx2FrontMacroRun& run,
                                                         u32 non_puller_methods) noexcept {
    return run.count == 0 && run.method >= non_puller_methods && Nx2FrontMacroDirect(run);
}

/// True when an increase-once command header hands its argument batch to the 3D front macro
/// engine. The method starts in the macro register range and the batch carries arguments.
[[nodiscard]] constexpr bool Nx2FrontMacroDispatchOnce(const Nx2FrontMacroRun& run,
                                                       u32 macro_registers_start) noexcept {
    return run.count != 0 && run.method >= macro_registers_start && Nx2FrontMacroDirect(run);
}

/// True when a front macro run may take the fast emit path: state blocks are on, same-value
/// writes are skipped, verification is off, the shadow RAM control tracks, the profiler is off,
/// no MME capture is active, the perf GPU path is on, no instance coalesce is pending and no draw
/// is pending. The fast emit flushes pending instances and forwards the draw-pending flag, and
/// these checks keep it from dropping a write the normal FrontWrite path would accept.
[[nodiscard]] constexpr bool Nx2FrontMacroFastTrack(bool state_blocks, bool skip_same, bool verify,
                                                    bool tracked_control, bool profile,
                                                    bool mme_capture, bool perf_gpu,
                                                    u32 pending_instances,
                                                    bool draw_pending) noexcept {
    return state_blocks && skip_same && !verify && tracked_control && !profile && !mme_capture &&
           perf_gpu && pending_instances == 0 && !draw_pending;
}

/// True when the x64 macro JIT run may use the fast emit: untraced, not a predicate run, the perf
/// GPU path is on, state blocks and same-value skipping are on, verification is off, the shadow
/// RAM control tracks, the profiler is off and no MME capture is active.
[[nodiscard]] constexpr bool Nx2FrontMacroJitFastTrack(bool predicate, bool traced, bool perf_gpu,
                                                       bool state_blocks, bool skip_same,
                                                       bool verify, bool tracked_control,
                                                       bool profile, bool mme_capture) noexcept {
    return !predicate && !traced && perf_gpu && state_blocks && skip_same && !verify &&
           tracked_control && !profile && !mme_capture;
}

/// True when a state write to `method` keeps the ready instance coalesce decision: only the draw
/// end and the vertex and index buffer first and count methods invalidate it.
[[nodiscard]] constexpr bool Nx2FrontMacroKeepsInstanceCoalesce(
    u32 method, const std::array<u32, 5>& keep_methods) noexcept {
    for (const u32 keep : keep_methods) {
        if (method == keep) {
            return true;
        }
    }
    return false;
}

} // namespace VideoCommon
