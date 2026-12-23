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
    std::uint64_t size = 0; // the bytes of its game files; 0 when not known
    int updates = 0;        // its update and DLC files the console does not have yet
};

struct Title
{
    std::string key;
    std::string name;
    std::string cover;
    std::vector<std::string> sources; // in the order the copies are given
    Label label = Label::none;
    std::uint64_t size = 0;
    int updates = 0;
};

// One title per key, in the order of its first copy. The name and the cover come from the first
// copy that has them; the size from the first copy that knows it; the updates from the copy that
// offers the most.
std::vector<Title> Merge(const std::vector<SourceGame> &games);

// The source a press of Download takes the title from: the first of the sources in the order of
// Settings that has it. Empty when none has it.
std::string DefaultSource(const std::vector<std::string> &title_sources,
                          const std::vector<std::string> &settings_order);

// What a press of Download does on a title's page: only a title that is not Installed downloads;
// an Installed one starts nothing from the Store.
enum class Action : std::uint8_t
{
    none,
    download,
};

Action TitleAction(bool installed);

} // namespace pe::ui::store
