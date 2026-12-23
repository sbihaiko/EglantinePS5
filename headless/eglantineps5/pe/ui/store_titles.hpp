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
// title_id is 16 capital hex digits, empty when unknown; file_format is the game file's format
// ("NSP", or a source's name and then the format).
struct SourceGame
{
    std::string key;
    std::string name;
    std::string cover;
    std::string source;
    bool installed = false;
    bool update_offered = false;
    std::string title_id;
    std::string file_format;
};

struct Title
{
    std::string key;
    std::string name;
    std::string cover;
    std::vector<std::string> sources; // in the order the copies are given
    Label label = Label::none;
    std::string title_id;
    std::string format; // "NSP" or "XCI", capitals; empty when unknown
};

// One title per key, in the order of its first copy. The name, the cover, the title ID and the
// format come from the first copy that has them.
std::vector<Title> Merge(const std::vector<SourceGame> &games);

// The format of a game file as the store shows it: the last word of file_format, in capitals.
std::string FormatOf(const std::string &file_format);

} // namespace pe::ui::store
