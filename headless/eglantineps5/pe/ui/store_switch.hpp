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

// EDEN_STORE_SEARCH=1: Triangle asks for a search on the system keyboard; the grid keeps the titles that
// match it by a part of the name or of the title ID (pe/ui/store_filter.hpp).
[[nodiscard]] inline bool store_search() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_SEARCH");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_FILTERS=1: the Store shows the filter chips (source, format, kind, state) above the grid.
[[nodiscard]] inline bool store_filters() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_FILTERS");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_EMPTY=1: the Store says when no source is set up (with a link to Settings > Downloads) and
// when no title matches the search and the filters.
[[nodiscard]] inline bool store_empty() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_EMPTY");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_TITLE=1: Cross on a Store tile opens the title page (pe/ui/store.cpp).
[[nodiscard]] inline bool store_title() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_TITLE");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_DOWNLOAD=1: Cross on the title page queues the title from its first source in Settings
// order, with no dialog (pe/ui/store.cpp).
[[nodiscard]] inline bool store_download() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_DOWNLOAD");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_DOWNLOAD_OPTIONS=1: the source dialog is the Download options panel. It starts on the default
// source and marks it, and Square on a title page opens it (pe/ui/remote.cpp, pe/ui/store.cpp).
[[nodiscard]] inline bool download_options() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_DOWNLOAD_OPTIONS");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_PLAY=1: Triangle on the title page queues the title first and opens the download dialog,
// which starts the game when it ends (pe/ui/store.cpp).
[[nodiscard]] inline bool store_play() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_PLAY");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

// EDEN_STORE_EVERYTHING=1: Options on the title page queues the game file, each update and each DLC
// of the title from its first source in Settings order (pe/ui/store.cpp).
[[nodiscard]] inline bool store_everything() noexcept
{
    static const bool enabled = [] {
        const char *const value = std::getenv("EDEN_STORE_EVERYTHING");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // namespace pe::ui
