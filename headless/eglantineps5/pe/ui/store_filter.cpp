// EglantinePS5 - The Store's search and filters: which titles the grid keeps.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/store_filter.hpp"

#include <algorithm>
#include <cctype>

namespace pe::ui::store
{

namespace
{

bool Contains(const std::string &haystack, const std::string &needle)
{
    const auto lower = [](std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    return lower(haystack).find(lower(needle)) != std::string::npos;
}

} // namespace

bool Matches(const Title &title, const Query &query)
{
    if (!query.text.empty() && !Contains(title.name, query.text) && !Contains(title.title_id, query.text))
        return false;
    if (!query.source.empty() &&
        std::find(title.sources.begin(), title.sources.end(), query.source) == title.sources.end())
        return false;
    if (!query.format.empty() && title.format != query.format)
        return false;
    if (query.updates_only && title.label != Label::update_available)
        return false;
    switch (query.state)
    {
    case StateFilter::any:
        break;
    case StateFilter::available:
        if (title.label != Label::none)
            return false;
        break;
    case StateFilter::installed:
        if (title.label == Label::none)
            return false;
        break;
    case StateFilter::update_available:
        if (title.label != Label::update_available)
            return false;
        break;
    }
    return true;
}

std::vector<std::size_t> Visible(const std::vector<Title> &titles, const Query &query)
{
    std::vector<std::size_t> places;
    for (std::size_t i = 0; i < titles.size(); ++i)
        if (Matches(titles[i], query))
            places.push_back(i);
    return places;
}

std::vector<std::string> SourceNames(const std::vector<Title> &titles)
{
    std::vector<std::string> names;
    for (const Title &title : titles)
        for (const std::string &source : title.sources)
            if (std::find(names.begin(), names.end(), source) == names.end())
                names.push_back(source);
    return names;
}

} // namespace pe::ui::store
