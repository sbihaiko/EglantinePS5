// EglantinePS5 - The Store title page's rules: the source a one-press download takes, and the
// launch guard. Plain values only, so tools/launcher/store_title_check.cpp builds them without the
// launcher.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace pe::ui::store
{

// The index in title_sources of the first source in settings_order that has the title; -1 when none.
inline int DefaultSourceIndex(const std::vector<std::string> &settings_order,
                              const std::vector<std::string> &title_sources)
{
    for (const std::string &name : settings_order)
        for (std::size_t i = 0; i < title_sources.size(); ++i)
            if (title_sources[i] == name)
                return static_cast<int>(i);
    return -1;
}

// A title starts from the Store only when the console has it.
inline bool LaunchAllowed(bool installed)
{
    return installed;
}

} // namespace pe::ui::store
