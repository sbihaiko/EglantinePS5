// EglantinePS5 - The Performance switches of the launcher: one list for the settings screen, the
// dialogs and a game's own settings.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../../../src/nx2_perf_common.h"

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

// EDEN_NX2_PORT_PERF_COMMON=1: the #3166 common paths (ticket #55). The value is read once, by
// Eden::Nx2PerfCommon (src/nx2_perf_common.h): the launcher, the settings store and the guest
// memory service all call that one function. The Swap file row of a game's performance settings
// belongs to that port; off, the screens keep the base rows.
[[nodiscard]] inline bool nx2_perf_common() noexcept {
    return Eden::Nx2PerfCommon();
}

} // namespace pe::ui
