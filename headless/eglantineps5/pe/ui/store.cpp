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
            copies.push_back({game.key, game.name, game.cover, source, !game.remote, game.update_offered});
    return copies;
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
        cue(Cue::error);
        return;
    default:
        return;
    }
    if (store_focus_ != before)
        cue(Cue::focus);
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

} // namespace pe::ui
