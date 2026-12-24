// EglantinePS5 - The space check's switch.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

namespace pe::ui
{

// EDEN_SPACE_SCREEN=1: the source dialog shows the free space now and after the queue, and a
// download that does not fit is refused with the space it lacks (pe/ui/remote.cpp).
[[nodiscard]] inline bool space_screen() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_SPACE_SCREEN");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace pe::ui
