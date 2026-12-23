// EglantinePS5 - The Store's titles: the games of the download sources, each title once, with the
// label its grid tile shows. No UI here, so a host check can reach it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pe::ui::store
{

// "Installed" when the console has the title; "Update available" when an update or DLC of it is
// offered as well.
enum class Label : std::uint8_t
{
    none,
    installed,
    update_available,
};

// One source's copy of a game. key is the title's key: the same on every source that has the title.
struct SourceGame
{
    std::string key;
    std::string name;
    std::string cover;
    std::string source;
    bool installed = false;
    bool update_offered = false;
};

struct Title
{
    std::string key;
    std::string name;
    std::string cover;
    std::vector<std::string> sources; // in the order the copies are given
    Label label = Label::none;
};

// One title per key, in the order of its first copy. The name and the cover come from the first
// copy that has them.
std::vector<Title> Merge(const std::vector<SourceGame> &games);

} // namespace pe::ui::store
