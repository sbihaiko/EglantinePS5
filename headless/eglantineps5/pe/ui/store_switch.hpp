// EglantinePS5 - The Store tab's switch.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

namespace pe::ui
{

// EDEN_STORE_TAB=1: the header shows the Store tab between Library and Settings (pe/ui/store.cpp).
// The value is read once for the process; off, the header keeps its three tabs.
[[nodiscard]] inline bool store_tab() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_TAB");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_TITLE_PAGE=1: Cross on a Store title opens its title page (pe/ui/store.cpp).
[[nodiscard]] inline bool store_title_page() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_TITLE_PAGE");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_ONE_PRESS=1: Download on a title page queues the title from its default source, with
// no dialog; off, the title page's Download asks for the source as the Library does (pe/ui/store.cpp).
[[nodiscard]] inline bool store_one_press() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_ONE_PRESS");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace pe::ui
