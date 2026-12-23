// EglantinePS5 - The Store's search and filters: which titles the grid keeps. No UI here, so a host
// check can reach it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "pe/ui/store_titles.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pe::ui::store
{

// Which titles the grid keeps by their label: any; not on the console; on the console (with or
// without an update offered); with an update offered.
enum class StateFilter : std::uint8_t
{
    any,
    available,
    installed,
    update_available,
};

// What the grid keeps. An empty or any field keeps every title on that count.
struct Query
{
    std::string text;          // part of a name or of a title ID, in any case; empty: no search
    std::string source;        // a source's name; empty: any source
    std::string format;        // "NSP" or "XCI"; empty: any format
    bool updates_only = false; // only the titles with an update offered
    StateFilter state = StateFilter::any;
};

// Whether the title is kept by the query: every field of the query has to match.
bool Matches(const Title &title, const Query &query);

// The places in titles of the titles the query keeps, in their order.
std::vector<std::size_t> Visible(const std::vector<Title> &titles, const Query &query);

// The names of the sources the titles are on, each once, in the order they first appear.
std::vector<std::string> SourceNames(const std::vector<Title> &titles);

} // namespace pe::ui::store
