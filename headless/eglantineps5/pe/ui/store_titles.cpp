// EglantinePS5 - The Store's titles: the games of the download sources, each title once, with the
// label its grid tile shows.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/store_titles.hpp"

#include <algorithm>
#include <cctype>

namespace pe::ui::store
{

std::vector<Title> Merge(const std::vector<SourceGame> &games)
{
    std::vector<Title> titles;
    for (const SourceGame &game : games)
    {
        auto found = std::find_if(titles.begin(), titles.end(),
                                  [&](const Title &title) { return title.key == game.key; });
        if (found == titles.end())
        {
            titles.push_back({game.key, game.name, {}, {}, Label::none, {}, {}});
            found = titles.end() - 1;
        }
        if (found->cover.empty())
            found->cover = game.cover;
        if (found->title_id.empty())
            found->title_id = game.title_id;
        if (found->format.empty())
            found->format = FormatOf(game.file_format);
        if (std::find(found->sources.begin(), found->sources.end(), game.source) == found->sources.end())
            found->sources.push_back(game.source);
        if (game.installed)
        {
            const Label next = game.update_offered ? Label::update_available : Label::installed;
            if (next > found->label)
                found->label = next;
        }
    }
    return titles;
}

std::string FormatOf(const std::string &file_format)
{
    const std::size_t space = file_format.find_last_of(' ');
    std::string format = space == std::string::npos ? file_format : file_format.substr(space + 1);
    std::transform(format.begin(), format.end(), format.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return format;
}

} // namespace pe::ui::store
