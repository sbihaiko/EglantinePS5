// EglantinePS5 - The Store tab: one grid of the titles of the download sources, with their covers.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/launcher.hpp"

#include <algorithm>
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

// One copy of each game for each source that has it, for the store's merge.
std::vector<store::SourceGame> SourceCopies(const std::vector<Game> &games)
{
    std::vector<store::SourceGame> copies;
    for (const Game &game : games)
        for (const std::string &source : game.sources)
            copies.push_back({game.key, game.name, game.cover, source, !game.remote, game.update_offered,
                              game.source_bytes, game.source_updates});
    return copies;
}

// The game with a title's key: the one a Download of the title queues.
const Game *GameOf(const std::vector<Game> &games, const std::string &key)
{
    for (const Game &game : games)
        if (!key.empty() && game.key == key)
            return &game;
    return nullptr;
}

std::vector<std::string> SettingsOrder(const std::vector<SourceInfo> &sources)
{
    std::vector<std::string> names;
    for (const SourceInfo &source : sources)
        names.push_back(source.name);
    return names;
}

std::string Joined(const std::vector<std::string> &items)
{
    std::string joined;
    for (const std::string &item : items)
        joined += (joined.empty() ? "" : ", ") + item;
    return joined;
}

} // namespace

void Launcher::enter_store()
{
    store_titles_ = store::Merge(SourceCopies(games_));
    store_focus_ = 0;
}

void Launcher::press_store(Key key)
{
    const int count = static_cast<int>(store_titles_.size());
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
        break;
    case Key::down:
        if (store_focus_ + kColumns < count)
            store_focus_ += kColumns;
        break;
    case Key::circle:
        open(Screen::home, false);
        return;
    case Key::cross:
        if (!store_title_page() || store_titles_.empty())
        {
            cue(Cue::error);
            return;
        }
        open(Screen::title, true);
        return;
    default:
        return;
    }
    if (store_focus_ != before)
        cue(Cue::focus);
}

void Launcher::press_title(Key key)
{
    const store::Title &title = store_titles_[static_cast<std::size_t>(store_focus_)];
    switch (key)
    {
    case Key::circle:
        open(Screen::store, false);
        return;
    case Key::cross:
    {
        const Game *game = GameOf(games_, title.key);
        const bool installed = title.label != store::Label::none;
        if (game == nullptr || store::TitleAction(installed) != store::Action::download)
        {
            cue(Cue::error);
            return;
        }
        if (download_of(game->key) != nullptr)
        {
            say(tr("Already in the downloads."));
            cue(Cue::error);
            return;
        }
        if (!store_one_press())
        {
            if (game->sources.size() > 1)
                choose_source(*game, false);
            else
                download_from(*game, 0, false);
            return;
        }
        const std::string source = store::DefaultSource(game->sources, SettingsOrder(sources_.list));
        const auto at = std::find(game->sources.begin(), game->sources.end(), source);
        if (at == game->sources.end())
        {
            cue(Cue::error);
            return;
        }
        download_from(*game, static_cast<int>(at - game->sources.begin()), false);
        return;
    }
    default:
        return;
    }
}

void Launcher::draw_store(Canvas &c)
{
    gfx::DrawList &list = c.list;
    draw_frame(c, tr("Store"), tr("Select a game to begin"));

    // The rows that hold the focused tile stay on the screen.
    const int focus_row = store_focus_ / kColumns;
    const int first_row = std::max(0, focus_row - (kRows - 1));
    for (int i = 0; i < static_cast<int>(store_titles_.size()); ++i)
    {
        const int row = i / kColumns - first_row;
        if (row < 0 || row >= kRows)
            continue;
        const store::Title &title = store_titles_[static_cast<std::size_t>(i)];
        const float x = kLeft + static_cast<float>(i % kColumns) * (kTile + kGap);
        const float y = kTop + static_cast<float>(row) * kPitch;
        const Rect art{x, y, kTile, kTile};
        if (i == store_focus_)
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

void Launcher::draw_title(Canvas &c)
{
    const store::Title &title = store_titles_[static_cast<std::size_t>(store_focus_)];
    const bool installed = title.label != store::Label::none;
    draw_frame(c, title.name.c_str(), tr("Store"));
    cover(c, title.cover, {180.0f, 240.0f, 360.0f, 360.0f}, 14.0f);

    constexpr float kValues = 600.0f;
    const auto row = [&](float top, const char *label, const std::string &value, Color color)
    {
        text(c, label, kValues, baseline(top, 30.0f, th().size_small), th().size_small, th().meta);
        text_shrink(c, value, kValues + 260.0f, baseline(top, 36.0f, th().size_text), th().size_text, color, 1000.0f);
    };
    row(260.0f, tr("Size"), title.size > 0 ? downloads_rules::BytesLabel(title.size) : tr("Not known"), th().value);
    row(320.0f, tr("Sources"), Joined(title.sources), th().value);
    const std::string default_source = store::DefaultSource(title.sources, SettingsOrder(sources_.list));
    row(380.0f, tr("Default source"), default_source.empty() ? std::string{tr("Not known")} : default_source,
        th().accent_pale);
    row(440.0f, tr("Updates and DLC"), std::to_string(title.updates), th().value);
    if (installed)
        text(c, tr("Installed"), kValues, baseline(500.0f, 36.0f, th().size_text), th().size_text, th().accent);

    if (installed)
    {
        static constexpr Hint kInstalled[] = {{Pad::circle, TR("Back")}};
        draw_footer(c, kInstalled, 1);
    }
    else
    {
        static constexpr Hint kNotInstalled[] = {{Pad::cross, TR("Download")}, {Pad::circle, TR("Back")}};
        draw_footer(c, kNotInstalled, 2);
    }
}

} // namespace pe::ui
