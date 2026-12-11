// EglantinePS5 - The Performance switches of the launcher: one list for the settings screen, the
// dialogs and a game's own settings.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

namespace pe::ui
{

// The Performance switches, in the order of Preferences, of the launcher's rows and of the
// settings store (headless/settings_store.h, kPerformanceKeys). One list, so a new switch changes
// no count and no index by hand.
inline constexpr const char *kPerformanceKeys[] = {"block_list", "async_shaders", "fast_gpu",
                                                   "unsafe_cpu", "unsafe_dma", "reactive_flushing",
                                                   "skip_invalidation", "swap_file"};
inline constexpr int kPerformanceSwitches = int(sizeof(kPerformanceKeys) / sizeof(kPerformanceKeys[0]));
inline constexpr int kSwapFileKey = kPerformanceSwitches - 1;

// EDEN_NX2_PORT_PERF_COMMON=1: the #3166 common paths (ticket #55), read once. The Swap file row
// of a game's performance settings belongs to that port; off, the screens keep the base rows.
[[nodiscard]] inline bool nx2_perf_common() noexcept {
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_NX2_PORT_PERF_COMMON");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace pe::ui
