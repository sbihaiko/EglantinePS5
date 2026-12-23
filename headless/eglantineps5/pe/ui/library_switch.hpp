// EglantinePS5 - The queue-only Library's switch.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

namespace pe::ui
{

// EDEN_LIBRARY_QUEUE_ONLY=1: the Library lists the games on the console and the games in the queue
// (pe/ui/library.cpp). The value is read once for the process; off, it lists every game of its sources.
[[nodiscard]] inline bool library_queue_only() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_LIBRARY_QUEUE_ONLY");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace pe::ui
