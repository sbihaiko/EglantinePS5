// EglantinePS5 - The #3166 common paths' switch (ticket #55), read once for the process.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

namespace Eden {

// EDEN_NX2_PORT_PERF_COMMON=1: the #3166 common paths (ticket #55). Every site calls this one
// inline function, so the environment is read once into a single process-wide value: a check or a
// preview sets the variable before the first call, and every translation unit sees the same value.
// (src/guest_memory_service.inc, headless/settings_store.h and the launcher's performance_switches
// all call it; the core's VideoCore::PortSwitches::PerfCommon is the core's own copy.)
[[nodiscard]] inline bool Nx2PerfCommon() noexcept {
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_NX2_PORT_PERF_COMMON");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace Eden
