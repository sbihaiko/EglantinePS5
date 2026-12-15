// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bitset>
#include <limits>
#include <span>
#include <vector>

#include "common/common_types.h"

namespace Core {
class System;
}

namespace Tegra::Engines {

enum class EngineTypes : u32 {
    Nv01Timer,
    KeplerCompute,
    Maxwell3D,
    Fermi2D,
    MaxwellDMA,
    KeplerMemory,
};

class EngineInterface {
public:
    virtual ~EngineInterface() = default;

    /// Write the value to the register identified by method.
    virtual void CallMethod(Core::System& system, u32 method, u32 method_argument, bool is_last_call) = 0;

    /// Write multiple values to the register identified by method.
    virtual void CallMultiMethod(Core::System& system, u32 method, const u32* base_start, u32 amount, u32 methods_pending) = 0;

    /// EDEN_NX2_FRONT_SKIP_SAME=1: true when a write to `method` that repeats the value the
    /// register already holds has no side effect, so the front may drop it. Methods that trigger
    /// an action (draw, clear, launch, semaphore, macro, query and similar) return false.
    [[nodiscard]] virtual bool FrontSameValueHarmless(u32 method) const {
        return method < 0xE00 && method < execution_mask.size() && !execution_mask[method];
    }
    /// EDEN_NX2_FRONT_SKIP_SAME=1: the register whose value selects the shadow RAM mode, or ~0u
    /// when the engine has none.
    [[nodiscard]] virtual u32 FrontSameValueControlMethod() const {
        return ~u32{0};
    }
    /// EDEN_NX2_FRONT_SKIP_SAME=1: true when a repeated plain write has no side effect under the
    /// shadow RAM mode `control`. False for Replay, where the back writes the shadow value.
    [[nodiscard]] virtual bool FrontSameValueControlTracks(u32) const {
        return true;
    }
    /// EDEN_NX2_FRONT_SKIP_SAME=1: the engine's current shadow RAM control value, used when the
    /// front first tracks the engine.
    [[nodiscard]] virtual u32 FrontSameValueCurrentControl() const {
        return 0;
    }
    /// EDEN_NX2_FRONT_SKIP_SAME=1: true when a write to `method` may change any plain register on
    /// the back (a macro may write arbitrary registers).
    [[nodiscard]] virtual bool FrontSameValueInvalidatesAll(u32 method) const {
        return method >= 0xE00;
    }
    /// EDEN_NX2_FRONT_SKIP_SAME=1: plain registers a write to `method` may change on the back
    /// besides its own register.
    [[nodiscard]] virtual std::span<const u32> FrontSameValueChangedMethods(u32) const {
        return {};
    }

    void ConsumeSink(Core::System& system) {
        if (!method_sink.empty()) {
            ConsumeSinkImpl(system);
        }
    }

    std::bitset<(std::numeric_limits<u16>::max)()> execution_mask{};
    /// A Maxwell3D whose CallMethod takes its fast path (Nx2Perf): GpuSplit's back calls it
    /// without the virtual call.
    bool fast_maxwell3d{};
    std::vector<std::pair<u32, u32>> method_sink{};
    GPUVAddr current_dma_segment;
    bool current_dirty{};
    /// Fast draw (nx2_fast_draw.h): the engine reports its own changes (Maxwell3D); a method of any other
    /// engine ends draw reuse.
    bool reports_fast_draw_breaks{};
protected:
    virtual void ConsumeSinkImpl(Core::System& system) {
        for (auto [method, value] : method_sink) {
            CallMethod(system, method, value, true);
        }
        method_sink.clear();
    }
};

} // namespace Tegra::Engines
