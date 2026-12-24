// EglantinePS5 - The Store tab: one grid of the titles of the download sources, with their covers,
// and the search and the filters that narrow it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/launcher.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <future>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace pe::ui
{

using audio::Cue;

namespace
{

constexpr int kColumns = 6;
constexpr int kRows = 2;
constexpr float kTile = 240.0f;
constexpr float kGap = 24.0f;
constexpr float kLeft = 180.0f;
constexpr float kTop = 240.0f;
constexpr float kPitch = kTile + 92.0f;
constexpr float kChipTop = 168.0f;
constexpr float kChipHeight = 52.0f;
constexpr float kChipWidth = 280.0f;
constexpr float kChipGap = 14.0f;

// The Store's filter chips in the order they show; a chip is on with its switch (store_switch.hpp).
enum Chip : int
{
    chip_search,
    chip_source,
    chip_format,
    chip_kind,
    chip_state,
    chip_count,
};

bool ChipOn(int chip)
{
    return chip == chip_search ? store_search() : store_filters();
}

// The next chip that is on, from `from` in the direction of step; from itself when there is none.
int StepChip(int from, int step)
{
    for (int chip = from + step; chip >= 0 && chip < chip_count; chip += step)
        if (ChipOn(chip))
            return chip;
    return from;
}

// The value after current in values; the first one after the last, and the first one when current is not there.
template <typename T>
T NextOf(const std::vector<T> &values, const T &current)
{
    const auto at = std::find(values.begin(), values.end(), current);
    if (at == values.end() || std::next(at) == values.end())
        return values.front();
    return *std::next(at);
}

// One copy of each game for each source that has it, for the store's merge.
std::vector<store::SourceGame> SourceCopies(const std::vector<Game> &games)
{
    std::vector<store::SourceGame> copies;
    for (const Game &game : games)
        for (const std::string &source : game.sources)
            copies.push_back({game.key, game.name, game.cover, source, !game.remote, game.update_offered,
                              game.title_hex, game.format});
    return copies;
}

// The download sources' names in the order Settings lists them: the default source is the first of them with the title.
std::vector<std::string> SettingsOrder(const Sources &sources)
{
    std::vector<std::string> names;
    for (const SourceInfo &source : sources.list)
        names.push_back(source.name);
    return names;
}

} // namespace

void Launcher::enter_store()
{
    store_titles_ = store::Merge(SourceCopies(games_));
    sources_ = services_.sources();
    store_no_source_ = sources_.list.empty();
    const std::vector<std::string> names = store::SourceNames(store_titles_);
    if (std::find(names.begin(), names.end(), store_query_.source) == names.end())
        store_query_.source.clear();
    store_chip_ = -1;
    store_focus_ = 0;
    refresh_store_shown();
}

void Launcher::refresh_store_shown()
{
    store_shown_ = store::Visible(store_titles_, store_query_);
    store_focus_ = std::min(store_focus_, std::max(0, static_cast<int>(store_shown_.size()) - 1));
}

void Launcher::press_store(Key key)
{
    if (store_chip_ >= 0)
        return press_store_chip(key);
    const int count = static_cast<int>(store_shown_.size());
    const int before = store_focus_;
    switch (key)
    {
    case Key::left:
        if (store_focus_ > 0)
            --store_focus_;
        break;
    case Key::right:
        if (store_focus_ + 1 < count)
            ++store_focus_;
        break;
    case Key::up:
        if (store_focus_ - kColumns >= 0)
            store_focus_ -= kColumns;
        else if (StepChip(-1, 1) >= 0)
        {
            store_chip_ = StepChip(-1, 1);
            cue(Cue::focus);
            return;
        }
        break;
    case Key::down:
        if (store_focus_ + kColumns < count)
            store_focus_ += kColumns;
        break;
    case Key::circle:
        store_search_stop_ = true;
        open(Screen::home, false);
        return;
    case Key::cross:
        if (store_empty() && store_no_source_)
        {
            open(Screen::settings, true);
            prefs_ = services_.preferences();
            section_.snap(1.0f);
            open_sources();
            return;
        }
        if (store_title() && !store_shown_.empty())
        {
            open_store_title();
            return;
        }
        cue(Cue::error);
        return;
    case Key::triangle:
        if (store_search())
            open_store_search();
        return;
    default:
        return;
    }
    if (store_focus_ != before)
        cue(Cue::focus);
}

void Launcher::press_store_chip(Key key)
{
    const int before = store_chip_;
    switch (key)
    {
    case Key::left:
        store_chip_ = StepChip(store_chip_, -1);
        break;
    case Key::right:
        store_chip_ = StepChip(store_chip_, 1);
        break;
    case Key::down:
        store_chip_ = -1;
        break;
    case Key::circle:
        store_search_stop_ = true;
        store_chip_ = -1;
        open(Screen::home, false);
        return;
    case Key::cross:
        activate_store_chip();
        return;
    default:
        return;
    }
    if (store_chip_ != before)
        cue(Cue::focus);
}

void Launcher::activate_store_chip()
{
    switch (store_chip_)
    {
    case chip_search:
        open_store_search();
        return;
    case chip_source:
    {
        std::vector<std::string> values = store::SourceNames(store_titles_);
        values.insert(values.begin(), std::string{});
        store_query_.source = NextOf(values, store_query_.source);
        break;
    }
    case chip_format:
    {
        const std::vector<std::string> values = {std::string{}, "NSP", "XCI"};
        store_query_.format = NextOf(values, store_query_.format);
        break;
    }
    case chip_kind:
        store_query_.updates_only = !store_query_.updates_only;
        break;
    case chip_state:
    {
        const std::vector<store::StateFilter> values = {
            store::StateFilter::any, store::StateFilter::available, store::StateFilter::installed,
            store::StateFilter::update_available};
        store_query_.state = NextOf(values, store_query_.state);
        break;
    }
    default:
        return;
    }
    refresh_store_shown();
    cue(Cue::select);
}

void Launcher::open_store_search()
{
    if (store_search_.valid() && store_search_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    const std::string title = tr("Search by name or title ID");
    const std::string initial = store_query_.text;
    store_search_stop_ = false;
    try
    {
        store_search_ = std::async(std::launch::async, [this, title, initial]
                                   { return services_.edit_store_search(title, initial, store_search_stop_); });
    }
    catch (const std::exception &)
    {
        say(tr("The keyboard could not be opened."), true);
        cue(Cue::error);
    }
}

void Launcher::update_store_search()
{
    if (!store_search_.valid() || store_search_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    std::optional<std::string> answer;
    try
    {
        answer = store_search_.get();
    }
    catch (const std::exception &)
    {
        say(tr("The keyboard could not be opened."), true);
        cue(Cue::error);
        return;
    }
    if (!answer || store_search_stop_ || screen_ != Screen::store)
        return;
    store_query_.text = *answer;
    refresh_store_shown();
}

std::string Launcher::store_chip_label(int chip) const
{
    switch (chip)
    {
    case chip_search:
        return store_query_.text.empty() ? std::string{tr("Search")}
                                         : fill(tr("Search: {0}"), {store_query_.text});
    case chip_source:
        return fill(tr("Source: {0}"), {store_query_.source.empty() ? std::string{tr("Any")} : store_query_.source});
    case chip_format:
        return fill(tr("Format: {0}"), {store_query_.format.empty() ? std::string{tr("Any")} : store_query_.format});
    case chip_kind:
        return fill(tr("Kind: {0}"), {store_query_.updates_only ? std::string{tr("Update")} : std::string{tr("Any")}});
    case chip_state:
        switch (store_query_.state)
        {
        case store::StateFilter::available:
            return fill(tr("State: {0}"), {tr("Available")});
        case store::StateFilter::installed:
            return fill(tr("State: {0}"), {tr("Installed")});
        case store::StateFilter::update_available:
            return fill(tr("State: {0}"), {tr("Update available")});
        case store::StateFilter::any:
            break;
        }
        return fill(tr("State: {0}"), {tr("Any")});
    default:
        return {};
    }
}

void Launcher::draw_store_chips(Canvas &c)
{
    gfx::DrawList &list = c.list;
    float x = kLeft;
    for (int chip = 0; chip < chip_count; ++chip)
    {
        if (!ChipOn(chip))
            continue;
        const bool focused = store_chip_ == chip;
        list.rounded_rect({x, kChipTop, kChipWidth, kChipHeight}, 14.0f,
                          focused ? th().accent_pale : th().row);
        text_shrink(c, store_chip_label(chip), x + kChipWidth * 0.5f,
                    baseline(kChipTop + 12.0f, 30.0f, th().size_small), th().size_small,
                    focused ? th().on_accent : th().text, kChipWidth - 24.0f, Align::center);
        x += kChipWidth + kChipGap;
    }
}

void Launcher::draw_store(Canvas &c)
{
    gfx::DrawList &list = c.list;
    draw_frame(c, tr("Store"), tr("Select a game to begin"));
    if (store_search() || store_filters())
        draw_store_chips(c);

    if (store_empty() && store_no_source_)
    {
        text(c, tr("No download source is set up yet."), 960.0f, baseline(440.0f, 30.0f, th().size_text),
             th().size_text, th().body, Align::center);
        text(c, tr("Settings > Downloads"), 960.0f, baseline(496.0f, 30.0f, th().size_text), th().size_text,
             th().accent, Align::center);
        return;
    }
    if (store_empty() && store_shown_.empty())
    {
        text(c, tr("No title matches. Change the search or a filter."), 960.0f,
             baseline(440.0f, 30.0f, th().size_text), th().size_text, th().body, Align::center);
        return;
    }

    // The rows that hold the focused tile stay on the screen.
    const int focus_row = store_focus_ / kColumns;
    const int first_row = std::max(0, focus_row - (kRows - 1));
    for (int i = 0; i < static_cast<int>(store_shown_.size()); ++i)
    {
        const int row = i / kColumns - first_row;
        if (row < 0 || row >= kRows)
            continue;
        const store::Title &title = store_titles_[store_shown_[static_cast<std::size_t>(i)]];
        const float x = kLeft + static_cast<float>(i % kColumns) * (kTile + kGap);
        const float y = kTop + static_cast<float>(row) * kPitch;
        const Rect art{x, y, kTile, kTile};
        if (store_chip_ < 0 && i == store_focus_)
            list.rounded_rect({x - 6.0f, y - 6.0f, kTile + 12.0f, kTile + 12.0f}, 18.0f, th().accent);
        cover(c, title.cover, art, 14.0f);
        text_shrink(c, title.name, x + kTile * 0.5f, baseline(y + kTile + 8.0f, 36.0f, th().size_small),
                    th().size_small, th().text, kTile, Align::center);
        if (title.label == store::Label::installed)
            text(c, tr("Installed"), x + kTile * 0.5f, baseline(y + kTile + 44.0f, 30.0f, th().size_small),
                 th().size_small, th().accent, Align::center);
        else if (title.label == store::Label::update_available)
            text(c, tr("Update available"), x + kTile * 0.5f, baseline(y + kTile + 44.0f, 30.0f, th().size_small),
                 th().size_small, th().warning, Align::center);
    }
}

void Launcher::open_store_title()
{
    store_title_key_ = store_titles_[store_shown_[static_cast<std::size_t>(store_focus_)]].key;
    open(Screen::store_title, true);
}

const Game *Launcher::store_game(const std::string &key) const
{
    for (const Game &game : games_)
        if (game.key == key && !game.sources.empty())
            return &game;
    return nullptr;
}

int Launcher::default_source_of(const Game &game) const
{
    return store::DefaultSourceIndex(SettingsOrder(sources_), game.sources);
}

void Launcher::press_store_title(Key key)
{
    switch (key)
    {
    case Key::circle:
        open(Screen::store, false);
        return;
    case Key::cross:
        if (store_download())
            download_store_title(store::RequestOf(store::Action::download));
        return;
    case Key::triangle:
        if (store_play())
            download_store_title(store::RequestOf(store::Action::download_and_play));
        return;
    case Key::options:
        if (store_everything())
            download_store_title(store::RequestOf(store::Action::get_everything));
        return;
    case Key::square:
        if (download_options())
            open_store_download_options();
        return;
    default:
        return;
    }
}

void Launcher::download_store_title(store::Request request)
{
    const Game *game = store_game(store_title_key_);
    if (game == nullptr)
        return;
    if (!game->remote)
    {
        say(tr("Already on the console."), true);
        cue(Cue::error);
        return;
    }
    if (download_of(game->key) != nullptr)
    {
        say(tr("Already in the downloads."), true);
        cue(Cue::error);
        return;
    }
    const int source = store::DefaultSourceIndex(SettingsOrder(sources_), game->sources);
    if (source < 0)
    {
        say(tr("The source no longer has this game."), true);
        cue(Cue::error);
        return;
    }
    download_from(*game, source, request.first, request.everything);
}

void Launcher::open_store_download_options()
{
    const Game *game = store_game(store_title_key_);
    if (game == nullptr || !game->remote || !download_options_rules::Opens(game->sources.size()))
        return;
    if (download_of(game->key) != nullptr)
    {
        say(tr("Already in the downloads."), true);
        cue(Cue::error);
        return;
    }
    choose_source(*game, false);
}

void Launcher::draw_store_title(Canvas &c)
{
    const Game *game = store_game(store_title_key_);
    if (game == nullptr)
    {
        draw_frame(c, tr("Store"), tr("Select a game to begin"));
        return;
    }
    const int source = store::DefaultSourceIndex(SettingsOrder(sources_), game->sources);
    const std::string default_source =
        source < 0 ? std::string{tr("None")} : game->sources[static_cast<std::size_t>(source)];
    const std::string name = game->name;
    draw_frame(c, name.c_str(), fill(tr("Default source: {0}"), {default_source}).c_str());

    cover(c, game->cover, Rect{108.0f, 240.0f, 400.0f, 400.0f}, 16.0f);

    std::string names;
    for (const std::string &source_name : game->sources)
        names += (names.empty() ? "" : ", ") + source_name;
    const auto fact = [&c](const char *label, const std::string &value, float top)
    {
        text(c, label, 560.0f, baseline(top, 30.0f, th().size_small), th().size_small, th().copy, Align::left);
        text(c, value, 560.0f, baseline(top + 40.0f, 40.0f, th().size_text), th().size_text, th().text, Align::left);
    };
    fact(tr("SIZE"), game->size, 300.0f);
    fact(tr("SOURCES"), names, 420.0f);
    fact(tr("UPDATES AND DLC"), game->addons.empty() ? std::string{tr("None")} : game->addons, 540.0f);

    Hint hints[6];
    int count = 0;
    if (store_download())
        hints[count++] = {Pad::cross, TR("Download")};
    if (store_play())
        hints[count++] = {Pad::triangle, TR("Download and play")};
    if (store_everything())
        hints[count++] = {Pad::options, TR("Get everything")};
    if (download_options() && download_options_rules::Opens(game->sources.size()))
        hints[count++] = {Pad::square, TR("Download options")};
    hints[count++] = {Pad::circle, TR("Back")};
    draw_footer(c, hints, count);
}

} // namespace pe::ui
