// EglantinePS5 - The Download options panel's rules: when it opens, the row it starts on, and the
// default source it marks. Plain values only, so tools/launcher/download_options_check.cpp builds
// them without the launcher.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>

namespace pe::ui::download_options_rules
{

// Square opens the panel only when two or more sources have the title.
inline bool Opens(std::size_t sources)
{
    return sources >= 2;
}

// A new panel starts on the default source, or on the first row when a title has none.
inline int StartRow(int default_source)
{
    return default_source < 0 ? 0 : default_source;
}

// The panel marks the default source. A pick of another row does not move the mark.
inline bool IsDefault(int row, int default_source)
{
    return default_source >= 0 && row == default_source;
}

} // namespace pe::ui::download_options_rules
