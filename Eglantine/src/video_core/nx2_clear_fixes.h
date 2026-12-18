// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

// EDEN_NX2_CLEAR_FIXES=0 restores the clears from before the slot fixes, for an A/B. On unless
// set to 0. Read by VideoCore::CreateGPU per core, so a game's switch file applies it (#190).
namespace VideoCommon::ClearFixes {

inline std::atomic<bool> g_clear_fixes{true};

/// Called by VideoCore::CreateGPU: the frontend applies the game's switch file after static
/// initialization, so a file-scope constant would miss it.
inline void ReadSwitch() {
    const char* const value = std::getenv("EDEN_NX2_CLEAR_FIXES");
    g_clear_fixes.store(value == nullptr || value[0] != '0', std::memory_order_relaxed);
}

[[nodiscard]] inline bool Enabled() noexcept {
    return g_clear_fixes.load(std::memory_order_relaxed);
}

} // namespace VideoCommon::ClearFixes
