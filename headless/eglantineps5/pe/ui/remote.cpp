// EglantinePS5 - Launcher: games on download sources. The Library lists them beside the console's
// own, with the sources that have them; Cross downloads one and starts it once it is there (the
// download dialog), Square puts it in the download queue, and with several sources the source
// dialog asks which one first. Settings > Downloads shows the sources and the queue.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/downloads_rules.hpp"
#include "pe/ui/launcher.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace pe::ui
{

using audio::Cue;

namespace
{

// The download dialog: placed as the update dialog is (update.cpp).
constexpr Rect kPanel{560.0f, 196.0f, 800.0f, 688.0f};
constexpr float kCenterX = 960.0f;
constexpr float kRingY = 384.0f;
constexpr float kRingRadius = 96.0f;
constexpr float kRingWidth = 10.0f;
constexpr float kPi = 3.14159265f;
// The source dialog and Settings > Downloads: the dialog of Settings, rows under its title.
constexpr Rect kDialog{550.0f, 180.0f, 820.0f, 720.0f};
constexpr float kRowsTop = 384.0f;
constexpr float kRowPitch = 96.0f;
constexpr float kRowHeight = 94.0f;
constexpr int kRowsShown = 4;
constexpr Rect kWindow{592.0f, kRowsTop, 736.0f, kRowPitch * (kRowsShown - 1) + kRowHeight};
constexpr float kHints = 848.0f;
// How often the queue is looked at.
constexpr float kPollSeconds = 0.25f;
// How long a message stands where Settings > Downloads shows its buttons: with one source there is
// no row to move to, which is what takes a message away in the other dialogs.
constexpr float kMessageSeconds = 4.0f;

float share(const Download &download)
{
    return download.total > 0 ? std::clamp(static_cast<float>(static_cast<double>(download.done) /
                                                              static_cast<double>(download.total)),
                                           0.0f, 1.0f) :
                                0.0f;
}

std::string percent_of(const Download &download)
{
    return fill(tr("{0}%"), {std::to_string(static_cast<int>(share(download) * 100.0f))});
}

void progress_bar(gfx::DrawList &list, const Rect &bar, float amount, Color color)
{
    list.rounded_rect(bar, bar.h * 0.5f, th().panel_edge.with_alpha(0.22f));
    if (amount > 0.0f)
        list.rounded_rect({bar.x, bar.y, std::max(bar.h, bar.w * std::clamp(amount, 0.0f, 1.0f)), bar.h},
                          bar.h * 0.5f, color);
}

// A cloud of three puffs on a flat base, `width` wide, centred on (cx, cy).
void cloud(gfx::DrawList &list, float cx, float cy, float width, Color color)
{
    const float h = width * 0.56f;
    list.rounded_rect({cx - width * 0.5f, cy, width, h * 0.42f}, h * 0.21f, color);
    list.circle(cx - width * 0.23f, cy + h * 0.06f, width * 0.19f, color);
    list.circle(cx + width * 0.03f, cy - h * 0.12f, width * 0.27f, color);
    list.circle(cx + width * 0.28f, cy + h * 0.12f, width * 0.16f, color);
}

// A source field's label in the launcher's strings; labels from a catalog manifest stay as given.
std::string source_field_label(const std::string &label)
{
    if (label == "Name") return tr("Name");
    if (label == "Address") return tr("Address");
    if (label == "Token") return tr("Token");
    if (label == "User name") return tr("User name");
    if (label == "Password") return tr("Password");
    if (label == "Platform") return tr("Platform");
    return label;
}

constexpr const char *kSecretDots = "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2";

} // namespace

void Launcher::remote_cover(Canvas &c, const std::string &path, const Rect &r, float radius, float shadow)
{
    cover(c, path, r, radius, shadow);
    // Not on the console: the picture steps back...
    c.list.rounded_rect(r, radius, th().veil.with_alpha(0.45f));
    // ...and a cloud says where it is.
    const float size = std::max(24.0f, r.w * 0.32f);
    const float inset = std::max(4.0f, r.w * 0.05f);
    const float cx = r.x + r.w - inset - size * 0.5f;
    const float cy = r.y + r.h - inset - size * 0.5f;
    c.list.circle(cx, cy, size * 0.5f, th().panel.with_alpha(0.94f));
    c.list.ring(cx, cy, size * 0.5f, std::max(1.0f, size * 0.04f), th().accent_pale.with_alpha(0.55f));
    cloud(c.list, cx, cy - size * 0.04f, size * 0.60f, th().accent_pale);
}

const Download *Launcher::download_of(const std::string &key) const
{
    for (const Download &download : downloads_)
        if (!key.empty() && download.key == key)
            return &download;
    return nullptr;
}

std::string Launcher::remote_state(const Game &game, Color *color) const
{
    const Download *download = download_of(game.key);
    if (download == nullptr)
    {
        // Where it is: its source, or how many have it.
        *color = th().meta;
        return game.sources.size() == 1 ? game.sources.front() :
                                          fill(tr("{0} sources"), {std::to_string(game.sources.size())});
    }
    switch (download->state)
    {
    case DownloadState::queued:
        *color = th().accent_pale;
        if (library_queue_only() && download->paused)
            return tr("Paused");
        return tr("Queued");
    case DownloadState::downloading:
        *color = th().accent_pale;
        return percent_of(*download);
    case DownloadState::verifying:
        *color = th().accent_pale;
        return fill(tr("Checking {0}"), {percent_of(*download)});
    case DownloadState::failed:
        break;
    }
    *color = th().warning;
    return tr("Download failed");
}

void Launcher::poll_sources(float dt)
{
    if (source_test_waiting_)
    {
        const SourceTest test = services_.source_test();
        if (test.state == 2)
        {
            source_test_waiting_ = false;
            const int games = test.games;
            say(fill(games == 1 ? tr("{0}: {1} game") : tr("{0}: {1} games"), {test.name, std::to_string(games)}));
            cue(Cue::toggle);
        }
        else if (test.state == 3)
        {
            source_test_waiting_ = false;
            say(fill(tr("{0}: {1}"), {test.name, test.error}), true);
            cue(Cue::error);
        }
        else if (test.state != 1)
        {
            source_test_waiting_ = false;
        }
    }
    sources_wait_ += dt;
    download_time_ += dt;
    if (sources_wait_ >= kPollSeconds)
    {
        sources_wait_ = 0.0f;
        if (screen_ == Screen::downloads)
            refresh_downloads({});
        else
            downloads_ = services_.downloads();
        sources_ = services_.sources();
        // A source's games, a cover or a downloaded game changed: the Library reads its list again.
        if (sources_.generation != sources_generation_)
        {
            sources_generation_ = sources_.generation;
            rescan_ = true;
        }
        if (source_rows_.count != source_row_count())
            source_rows_.reset(source_row_count(), std::min(source_rows_.selected, source_row_count() - 1));
        // The lists the player asked for are in: what came of them.
        if (lists_asked_ && std::none_of(sources_.list.begin(), sources_.list.end(),
                                         [](const SourceInfo &source) { return source.refreshing; }))
        {
            lists_asked_ = false;
            int games = 0;
            std::vector<const SourceInfo *> failed;
            for (const SourceInfo &source : sources_.list)
            {
                if (source.online)
                    games += source.games;
                else
                    failed.push_back(&source);
            }
            if (failed.empty())
                say(fill(games == 1 ? tr("The game lists are read: {0} game.") : tr("The game lists are read: {0} games."),
                         {std::to_string(games)}));
            else if (failed.size() == 1)
                say(fill(tr("The game list of {0} could not be read."), {failed.front()->name}), true);
            else
                say(fill(tr("{0} game lists could not be read."), {std::to_string(failed.size())}), true);
        }
    }
    // The new list once the one being read is in.
    if (rescan_ && games_loaded_ && !scan_.valid())
    {
        rescan_ = false;
        start_scan();
    }
    const Download *shown = download_open_ ? download_of(download_game_.key) : nullptr;
    // The file it comes as: the name it has on the source it comes from.
    if (shown != nullptr && !shown->file.empty())
        download_file_ = shown->file;
    download_fraction_.target = shown != nullptr ? share(*shown) : download_fraction_.target;
    download_fraction_.update(dt, 9.0f);
    // The game being played is started once all of it is there.
    if (download_open_ && modal_ == Modal::download && shown == nullptr && selected_game_.empty())
    {
        download_open_ = false;
        modal_ = Modal::none;
        if (services_.game_exists(download_file_))
            launch(download_file_, download_game_.name, download_game_.cover);
        else
            cue(Cue::modal_close); // cancelled in the meantime
    }
}

void Launcher::download_from(const Game &game, int source, bool play)
{
    space_rules::Verdict verdict;
    if (store_space_check() && services_.space_for(game, source, &verdict))
    {
        space_verdict_ = verdict;
        space_game_ = game;
        space_source_ = source;
        space_play_ = play;
        open_modal(Modal::space);
        return;
    }
    enqueue_from(game, source, play);
}

void Launcher::press_space(Key key)
{
    switch (key)
    {
    case Key::circle:
        close_modal();
        return;
    case Key::cross:
        if (!space_verdict_.accept)
        {
            cue(Cue::error);
            return;
        }
        close_modal();
        enqueue_from(space_game_, space_source_, space_play_);
        return;
    default:
        return;
    }
}

void Launcher::draw_space(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    glass(c, kPanel, 28.0f, th().panel.with_alpha(0.97f), th().accent.with_alpha(0.38f), 1.8f);
    const float hints = kPanel.y + kPanel.h - 54.0f;
    const auto centred = [&](std::string_view value, float top, float line, float size, Color color)
    { text_shrink(c, value, kCenterX, baseline(top, line, size), size, color, kPanel.w - 96.0f, Align::center); };
    const bool fits = space_verdict_.accept;

    centred(tr("Space check"), 300.0f, 46.0f, th().size_heading, th().title);
    centred(space_game_.name, 370.0f, 40.0f, th().size_text, th().value);
    centred(fill(tr("Free space now: {0}"), {downloads_rules::BytesLabel(space_verdict_.free_now)}), 470.0f, 36.0f,
            th().size_text, th().value);
    centred(fill(tr("Free space after the queue: {0}"), {downloads_rules::BytesLabel(space_verdict_.free_after)}),
            520.0f, 36.0f, th().size_text, th().value);
    if (!fits)
    {
        centred(tr("There is not enough free space for this game."), 590.0f, 36.0f, th().size_text, th().warning);
        centred(fill(tr("Missing space: {0}"), {downloads_rules::BytesLabel(space_verdict_.missing)}), 640.0f, 36.0f,
                th().size_text, th().warning);
    }

    if (fits)
    {
        static constexpr Hint kFits[] = {{Pad::cross, TR("Download")}, {Pad::circle, TR("Back")}};
        draw_hints(c, kFits, 2, kPanel.x + 52.0f, hints, th().copy, kPanel.w - 104.0f);
    }
    else
    {
        static constexpr Hint kRefused[] = {{Pad::circle, TR("Back")}};
        draw_hints(c, kRefused, 1, kPanel.x + 52.0f, hints, th().copy, kPanel.w - 104.0f);
    }
    list.pop_opacity();
}

void Launcher::enqueue_from(const Game &game, int source, bool play)
{
    if (!services_.download(game, source, play))
    {
        say(tr("The source no longer has this game."), true);
        cue(Cue::error);
        return;
    }
    downloads_ = services_.downloads();
    // A title that enters the queue joins the queue-only Library at its next read.
    rescan_ = rescan_ || library_queue_only();
    if (!play)
    {
        say(services_.downloads_screen() ? tr("Added to the downloads. Downloads shows the queue.") :
                                           tr("Added to the downloads. Settings, Downloads shows the queue."));
        cue(Cue::select);
        return;
    }
    download_game_ = game;
    download_file_ = game.file;
    download_open_ = true;
    download_time_ = 0.0f;
    const Download *download = download_of(game.key);
    download_fraction_.snap(download != nullptr ? share(*download) : 0.0f);
    modal_ = modal_shown_ = Modal::download;
    message_.clear();
    cue(Cue::modal_open);
}

void Launcher::play_remote(const Game &game)
{
    // Already coming: from the source it comes from, now first.
    if (const Download *download = download_of(game.key))
    {
        const auto at = std::find(game.sources.begin(), game.sources.end(), download->source);
        download_from(game, at != game.sources.end() ? static_cast<int>(at - game.sources.begin()) : 0, true);
        return;
    }
    if (game.sources.size() > 1)
        choose_source(game, true);
    else
        download_from(game, 0, true);
}

void Launcher::queue_remote(const Game &game)
{
    if (download_of(game.key) != nullptr)
    {
        const bool cancelled = services_.cancel_download(game.key);
        downloads_ = services_.downloads();
        say(cancelled ? tr("Download cancelled.") : tr("Could not cancel the download."), !cancelled);
        cue(cancelled ? Cue::back : Cue::error);
        return;
    }
    if (game.sources.size() > 1)
        choose_source(game, false);
    else
        download_from(game, 0, false);
}

// ---------------------------------------------------------------- which source

void Launcher::choose_source(const Game &game, bool play)
{
    choice_game_ = game;
    choice_play_ = play;
    open_modal(Modal::source);
    choice_rows_.visible = kRowsShown;
    choice_rows_.pitch = kRowPitch;
    const int start = download_options() ? download_options_rules::StartRow(default_source_of(game)) : 0;
    choice_rows_.reset(static_cast<int>(game.sources.size()), start);
}

void Launcher::press_choice(Key key)
{
    switch (key)
    {
    case Key::circle:
        close_modal();
        return;
    case Key::up:
    case Key::down:
        if (choice_rows_.move(key == Key::down ? 1 : -1))
            cue(Cue::focus);
        return;
    case Key::cross:
    {
        const Game game = choice_game_;
        modal_ = Modal::none;
        download_from(game, choice_rows_.selected, choice_play_);
        return;
    }
    default:
        return;
    }
}

void Launcher::draw_choice(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    list.push_transform(1.0f - 0.03f * (1.0f - open) * motion(), 960.0f, 540.0f, 0.0f,
                        (1.0f - open) * 26.0f * motion());
    glass(c, kDialog, 26.0f, th().panel.with_alpha(0.97f), th().panel_edge.with_alpha(0.66f), 1.6f);
    text_shrink(c, download_options() ? tr("Download options") : tr("Download from"), 592.0f,
                baseline(218.0f, 62.0f, th().size_display), th().size_display, th().title, 736.0f);
    text_fit(c, choice_game_.name, 592.0f, baseline(291.0f, 32.0f, th().size_small), th().size_small,
             th().note, 736.0f);
    text_shrink(c, tr("Several sources have this game. Which one should it come from?"), 592.0f,
                baseline(328.0f, 34.0f, th().size_small), th().size_small, th().copy, 736.0f);

    list.push_clip({kWindow.x - 24.0f, kWindow.y - 6.0f, kWindow.w + 48.0f, kWindow.h + 12.0f});
    const auto row_top = [&](int row)
    { return kRowsTop + static_cast<float>(row) * kRowPitch - choice_rows_.scroll(); };
    for (int row = choice_rows_.first_row(); row <= choice_rows_.last_row(); ++row)
    {
        list.push_opacity(choice_rows_.row_alpha(row, kRowHeight));
        plate_rest(c, row_plate(), {592.0f, row_top(row), 736.0f, kRowHeight});
        list.pop_opacity();
    }
    plate_focus(c, row_plate(),
                {592.0f, kRowsTop + choice_rows_.cursor() - choice_rows_.scroll(), 736.0f, kRowHeight}, 1.0f);
    const int default_row = download_options() ? default_source_of(choice_game_) : -1;
    for (int row = choice_rows_.first_row(); row <= choice_rows_.last_row(); ++row)
    {
        if (row >= static_cast<int>(choice_game_.sources.size()))
            continue;
        const std::string &name = choice_game_.sources[static_cast<std::size_t>(row)];
        const float top = row_top(row);
        list.push_opacity(choice_rows_.row_alpha(row, kRowHeight));
        // Its name, and where it is under it.
        std::string address;
        for (const SourceInfo &source : sources_.list)
            if (source.name == name)
                address = source.address;
        const bool marked = download_options_rules::IsDefault(row, default_row);
        text_fit(c, name, 628.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().value,
                 marked ? 360.0f : 664.0f);
        if (marked)
            text(c, tr("Default source"), 1300.0f, baseline(top + 14.0f, 30.0f, th().size_small), th().size_small,
                 th().accent, Align::right);
        text_fit(c, address, 628.0f, baseline(top + 52.0f, 28.0f, th().size_small), th().size_small, th().meta, 664.0f);
        list.pop_opacity();
    }
    list.pop_clip();
    scrollbar(c, choice_rows_, 1340.0f, kWindow.y, kWindow.h);

    static constexpr Hint kChoice[] = {
        {Pad::updown, TR("Select")}, {Pad::cross, TR("Download")}, {Pad::circle, TR("Back")}};
    draw_hints(c, kChoice, 3, 592.0f, kHints, th().copy, 736.0f);
    list.pop_transform();
    list.pop_opacity();
}

// ---------------------------------------------------------------- the download dialog

void Launcher::press_download(Key key)
{
    const Download *download = download_of(download_game_.key);
    switch (key)
    {
    case Key::circle:
        // It goes on in the background; the game is not started.
        download_open_ = false;
        close_modal();
        return;
    case Key::square:
        if (download != nullptr)
        {
            (void)services_.cancel_download(download_game_.key);
            downloads_ = services_.downloads();
        }
        download_open_ = false;
        say(tr("Download cancelled."));
        modal_ = Modal::none;
        cue(Cue::back);
        return;
    case Key::cross:
        if (download != nullptr && download->state == DownloadState::failed)
        {
            // From the source it came from.
            const auto at = std::find(download_game_.sources.begin(), download_game_.sources.end(), download->source);
            (void)services_.download(download_game_,
                                     at != download_game_.sources.end() ?
                                         static_cast<int>(at - download_game_.sources.begin()) : 0,
                                     true);
            downloads_ = services_.downloads();
            download_time_ = 0.0f;
            cue(Cue::select);
        }
        return;
    default:
        return;
    }
}

void Launcher::draw_download(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    list.push_transform(1.0f - 0.04f * (1.0f - open) * motion(), kCenterX, 540.0f, 0.0f,
                        (1.0f - open) * 30.0f * motion());
    glass(c, kPanel, 28.0f, th().panel.with_alpha(0.97f), th().accent.with_alpha(0.38f), 1.8f);
    const float hints = kPanel.y + kPanel.h - 54.0f;
    const Download *download = download_of(download_game_.key);
    const bool failed = download != nullptr && download->state == DownloadState::failed;
    const bool checking = download != nullptr && download->state == DownloadState::verifying;
    const bool running = download != nullptr && (download->state == DownloadState::downloading || checking);
    const Color accent = failed ? th().warning : th().accent;
    const auto centred = [&](std::string_view value, float top, float line, float size, Color color)
    { text_shrink(c, value, kCenterX, baseline(top, line, size), size, color, kPanel.w - 96.0f, Align::center); };

    // The game's cover in the ring, the ring filling as it downloads.
    list.circle(kCenterX, kRingY, kRingRadius - kRingWidth, th().base.with_alpha(0.55f));
    list.ring(kCenterX, kRingY, kRingRadius, kRingWidth, th().panel_edge.with_alpha(0.22f));
    const float amount = tween::clamp01(download_fraction_.value);
    if (running || failed)
        arc(list, kCenterX, kRingY, kRingRadius, kRingWidth, -kPi * 0.5f, 2.0f * kPi * amount, accent);
    else
        arc(list, kCenterX, kRingY, kRingRadius, kRingWidth, download_time_ * 4.2f,
            kPi * (0.55f + 0.45f * std::sin(download_time_ * 2.1f)), accent);
    const float art = (kRingRadius - kRingWidth) * 2.0f * 0.70710678f;
    cover(c, download_game_.cover, {kCenterX - art * 0.5f, kRingY - art * 0.5f, art, art}, 12.0f);

    centred(download_game_.name, 506.0f, 46.0f, th().size_heading, th().title);
    std::string state;
    if (failed)
        state = tr("The download stopped");
    else if (checking)
        state = fill(tr("Checking the game files {0}"), {percent_of(*download)});
    else if (running)
        state = fill(tr("Downloading {0}"), {percent_of(*download)});
    else if (download != nullptr)
    {
        // Another game is downloading first.
        std::string other;
        for (const Download &before : downloads_)
            if (before.state == DownloadState::downloading || before.state == DownloadState::verifying)
                other = before.name;
        state = other.empty() ? std::string{tr("Waiting to download")} : fill(tr("Waiting for {0}"), {other});
    }
    else
        state = tr("Preparing");
    centred(state, 560.0f, 32.0f, th().size_text, failed ? th().warning : th().value);

    progress_bar(list, {kPanel.x + 96.0f, 618.0f, kPanel.w - 192.0f, 8.0f}, amount, accent);
    if (failed)
    {
        notice_block(c, download->error, kPanel.x + 72.0f, baseline(642.0f, 30.0f, th().size_small), th().size_small, 28.0f,
                     th().copy, kPanel.w - 144.0f, 2, false);
    }
    else if (download != nullptr && download->total > 0)
    {
        std::string line = downloads_rules::BytesLabel(download->done) + "  /  " + downloads_rules::BytesLabel(download->total);
        if (running && !checking && download->rate > 0)
            line += "  ·  " + downloads_rules::RateLabel(download->rate);
        if (running && !checking && download->rate > 0 && download->total > download->done)
        {
            const int whole = std::max(1, static_cast<int>(std::ceil(static_cast<double>(download->total - download->done) /
                                                                     static_cast<double>(download->rate))));
            line += "  ·  ";
            line += whole < 90 ? fill(tr("About {0} s left"), {std::to_string(whole)}) :
                                 fill(tr("About {0} min left"), {std::to_string((whole + 59) / 60)});
        }
        centred(line, 642.0f, 32.0f, th().size_small, th().accent_pale);
    }
    if (!failed)
    {
        // Where it comes from, and what happens then.
        if (download != nullptr && !download->source.empty())
            centred(fill(tr("From {0}"), {download->source}), 676.0f, 28.0f, th().size_small, th().meta);
        centred(tr("The game starts when the download is done."), 706.0f, 30.0f, th().size_small, th().copy);
    }

    if (failed)
    {
        static constexpr Hint kFailed[] = {
            {Pad::cross, TR("Try again")}, {Pad::square, TR("Cancel download")}, {Pad::circle, TR("Close")}};
        draw_hints(c, kFailed, 3, kPanel.x + 52.0f, hints, th().copy, kPanel.w - 104.0f);
    }
    else
    {
        static constexpr Hint kRunning[] = {{Pad::circle, TR("Download in the background")},
                                            {Pad::square, TR("Cancel download")}};
        draw_hints(c, kRunning, 2, kPanel.x + 52.0f, hints, th().copy, kPanel.w - 104.0f);
    }
    list.pop_transform();
    list.pop_opacity();
}

// ---------------------------------------------------------------- Settings > Downloads

std::size_t Launcher::source_queue_size() const
{
    return services_.downloads_screen() ? 0 : downloads_.size();
}

int Launcher::source_row_count() const
{
    // The sources, the add row when sources can be edited, then the downloads.
    const int add = services_.source_editing() ? 1 : 0;
    return static_cast<int>(sources_.list.size()) + add + static_cast<int>(source_queue_size());
}

void Launcher::open_sources()
{
    downloads_ = services_.downloads();
    sources_ = services_.sources();
    open_modal(Modal::sources);
    source_rows_.visible = kRowsShown;
    source_rows_.pitch = kRowPitch;
    source_rows_.reset(source_row_count(), 0);
}

void Launcher::read_lists_again()
{
    services_.refresh_sources();
    sources_ = services_.sources();
    lists_asked_ = true;
    say(tr("Reading the game lists..."));
    cue(Cue::select);
}

void Launcher::back_to_sources(int selected)
{
    modal_ = modal_shown_ = Modal::sources;
    option_ = 0;
    downloads_ = services_.downloads();
    sources_ = services_.sources();
    source_rows_.reset(source_row_count(), selected);
    message_.clear();
    cue(Cue::modal_close);
}

void Launcher::press_sources(Key key)
{
    const bool editing = services_.source_editing();
    switch (key)
    {
    case Key::circle:
        close_modal();
        return;
    case Key::up:
    case Key::down:
        if (source_rows_.move(key == Key::down ? 1 : -1))
        {
            message_.clear();
            cue(Cue::focus);
        }
        return;
    case Key::l1:
    case Key::r1:
    {
        if (!editing)
            return;
        const int row = source_rows_.selected;
        const int sources = static_cast<int>(sources_.list.size());
        if (row >= sources)
            return;
        const int delta = key == Key::l1 ? -1 : 1;
        if (services_.move_source(row, delta))
        {
            sources_ = services_.sources();
            downloads_ = services_.downloads();
            source_rows_.reset(source_row_count(), row + delta);
            say(delta < 0 ? tr("Source moved up.") : tr("Source moved down."));
            cue(Cue::focus);
        }
        return;
    }
    case Key::cross:
    case Key::square:
    case Key::triangle:
        break;
    default:
        return;
    }
    const int row = source_rows_.selected;
    const int sources = static_cast<int>(sources_.list.size());
    if (row < sources)
    {
        if (!editing)
        {
            // Without source editing, Cross still reads the source lists again.
            if (key == Key::cross)
                read_lists_again();
            return;
        }
        if (key == Key::cross)
        {
            open_source_form(sources_.list[static_cast<std::size_t>(row)].type, row);
            return;
        }
        if (key == Key::square)
        {
            read_lists_again();
            return;
        }
        // Test: read the source's game list on its own.
        if (services_.start_source_test(row))
        {
            source_test_waiting_ = true;
            say(fill(tr("Reading the game list of {0}..."), {sources_.list[static_cast<std::size_t>(row)].name}));
            cue(Cue::select);
        }
        return;
    }
    if (editing && row == sources)
    {
        if (key == Key::cross)
            open_source_add();
        return;
    }
    const int first_queue = sources + (editing ? 1 : 0);
    if (row - first_queue >= static_cast<int>(source_queue_size()) || row < first_queue)
        return;
    const Download download = downloads_[static_cast<std::size_t>(row - first_queue)];
    if (key == Key::square)
    {
        const bool cancelled = services_.cancel_download(download.key);
        downloads_ = services_.downloads();
        source_rows_.reset(source_row_count(), std::min(row, std::max(0, source_row_count() - 1)));
        say(cancelled ? tr("Download cancelled.") : tr("Could not cancel the download."), !cancelled);
        cue(cancelled ? Cue::back : Cue::error);
    }
    else if (key == Key::cross && download.state == DownloadState::failed)
    {
        // Again, from the source it came from.
        for (const Game &game : games_)
            if (game.key == download.key)
            {
                const auto at = std::find(game.sources.begin(), game.sources.end(), download.source);
                (void)services_.download(game, at != game.sources.end() ? static_cast<int>(at - game.sources.begin()) : 0,
                                         false);
            }
        downloads_ = services_.downloads();
        source_rows_.reset(source_row_count(), std::min(row, std::max(0, source_row_count() - 1)));
        say(tr("Trying again."));
        cue(Cue::select);
    }
}

void Launcher::open_source_add()
{
    source_types_ = services_.source_types();
    open_modal(Modal::source_add);
    source_add_rows_.visible = kRowsShown;
    source_add_rows_.pitch = kRowPitch;
    source_add_rows_.reset(static_cast<int>(source_types_.size()), 0);
}

void Launcher::press_source_add(Key key)
{
    switch (key)
    {
    case Key::circle:
        back_to_sources(source_rows_.selected);
        return;
    case Key::up:
    case Key::down:
        if (source_add_rows_.move(key == Key::down ? 1 : -1))
            cue(Cue::focus);
        return;
    case Key::cross:
        break;
    default:
        return;
    }
    const int row = source_add_rows_.selected;
    if (row < 0 || row >= static_cast<int>(source_types_.size()))
        return;
    if (source_types_[static_cast<std::size_t>(row)].refused)
    {
        // A refused catalog cannot be added; its reason stays on its row.
        cue(Cue::error);
        return;
    }
    open_source_form(source_types_[static_cast<std::size_t>(row)].type, -1);
}

void Launcher::open_source_form(const std::string &type, int index)
{
    if (source_keyboard_.valid())
    {
        source_keyboard_stop_ = true;
        source_keyboard_.wait();
    }
    source_form_ = services_.source_form(type, index);
    source_form_remove_armed_ = false;
    open_modal(Modal::source_form);
    source_form_rows_.visible = kRowsShown;
    source_form_rows_.pitch = kRowPitch;
    source_form_rows_.reset(1 + static_cast<int>(source_form_.fields.size()), 0);
}

void Launcher::edit_source_field()
{
    if (source_keyboard_.valid() && source_keyboard_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    const int row = source_form_rows_.selected;
    std::string title;
    std::string initial;
    bool secret = false;
    bool numeric = false;
    if (row == 0)
    {
        title = tr("Name");
        initial = source_form_.name;
    }
    else
    {
        const int at = row - 1;
        if (at < 0 || at >= static_cast<int>(source_form_.fields.size()))
            return;
        const SourceFieldEntry &field = source_form_.fields[static_cast<std::size_t>(at)];
        title = source_field_label(field.label);
        secret = field.secret;
        numeric = field.kind == 3;
        initial = secret ? std::string{} : field.value;
    }
    source_keyboard_row_ = row;
    source_keyboard_stop_ = false;
    try
    {
        source_keyboard_ = std::async(std::launch::async,
                                      [this, title, initial, secret, numeric]
                                      {
                                          return services_.edit_source_field(title, initial, secret, numeric,
                                                                             source_keyboard_stop_);
                                      });
    }
    catch (const std::exception &)
    {
        say(tr("The keyboard could not be opened."), true);
        cue(Cue::error);
    }
}

void Launcher::update_source_form()
{
    if (!source_keyboard_.valid() || source_keyboard_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    std::optional<std::string> answer;
    try
    {
        answer = source_keyboard_.get();
    }
    catch (const std::exception &)
    {
        if (modal_ == Modal::source_form)
        {
            say(tr("The keyboard could not be opened."), true);
            cue(Cue::error);
        }
        return;
    }
    if (!answer || source_keyboard_stop_ || modal_ != Modal::source_form)
        return;
    message_.clear();
    if (source_keyboard_row_ == 0)
    {
        source_form_.name = *answer;
        return;
    }
    const int at = source_keyboard_row_ - 1;
    if (at < 0 || at >= static_cast<int>(source_form_.fields.size()))
        return;
    SourceFieldEntry &field = source_form_.fields[static_cast<std::size_t>(at)];
    field.value = *answer;
    if (field.secret && !answer->empty())
        field.has_value = true;
    if (!field.secret)
        field.has_value = !answer->empty();
}

void Launcher::save_source_form()
{
    const SourceSaveResult result = services_.save_source(source_form_);
    if (result.ok)
    {
        const int edited = source_form_.index;
        sources_ = services_.sources();
        downloads_ = services_.downloads();
        modal_ = modal_shown_ = Modal::sources;
        option_ = 0;
        const int count = static_cast<int>(sources_.list.size());
        const int selected = edited >= 0 ? std::min(edited, std::max(0, count - 1)) : std::max(0, count - 1);
        source_rows_.reset(source_row_count(), selected);
        message_.clear();
        say(tr("Source saved."));
        cue(Cue::toggle);
        return;
    }
    switch (result.problem)
    {
    case SourceSaveProblem::empty_name:
        say(tr("Type a name for the source."), true);
        break;
    case SourceSaveProblem::empty_required:
        say(fill(tr("Fill in {0} before you save."), {source_field_label(result.label)}), true);
        break;
    case SourceSaveProblem::duplicate_name:
        say(fill(tr("Another source is named {0}."), {result.label}), true);
        break;
    case SourceSaveProblem::cannot_write:
        say(tr("Could not write sources.json."), true);
        break;
    case SourceSaveProblem::none:
        say(tr("Could not save the source."), true);
        break;
    }
    cue(Cue::error);
}

void Launcher::press_source_form(Key key)
{
    switch (key)
    {
    case Key::circle:
        source_keyboard_stop_ = true;
        source_form_remove_armed_ = false;
        modal_ = Modal::sources;
        modal_shown_ = Modal::sources;
        option_ = 0;
        message_.clear();
        cue(Cue::modal_close);
        return;
    case Key::up:
    case Key::down:
        if (source_form_rows_.move(key == Key::down ? 1 : -1))
        {
            source_form_remove_armed_ = false;
            message_.clear();
            cue(Cue::focus);
        }
        return;
    case Key::cross:
        source_form_remove_armed_ = false;
        edit_source_field();
        return;
    case Key::triangle:
        source_form_remove_armed_ = false;
        save_source_form();
        return;
    case Key::square:
        if (!source_form_.editing)
            return;
        if (!source_form_remove_armed_)
        {
            source_form_remove_armed_ = true;
            say(tr("Press Square again to remove this source."), true);
            cue(Cue::notify);
            return;
        }
        source_form_remove_armed_ = false;
        if (services_.remove_source(source_form_.index))
        {
            const int removed = source_form_.index;
            sources_ = services_.sources();
            downloads_ = services_.downloads();
            modal_ = modal_shown_ = Modal::sources;
            option_ = 0;
            source_rows_.reset(source_row_count(), std::max(0, removed - 1));
            message_.clear();
            say(tr("Source removed."));
            cue(Cue::back);
        }
        else
        {
            say(tr("Could not remove the source."), true);
            cue(Cue::error);
        }
        return;
    default:
        return;
    }
}

void Launcher::draw_source_add(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    list.push_transform(1.0f - 0.03f * (1.0f - open) * motion(), 960.0f, 540.0f, 0.0f,
                        (1.0f - open) * 26.0f * motion());
    glass(c, kDialog, 26.0f, th().panel.with_alpha(0.97f), th().panel_edge.with_alpha(0.66f), 1.6f);
    text_shrink(c, tr("Add source"), 592.0f, baseline(218.0f, 62.0f, th().size_display), th().size_display, th().title,
                736.0f);
    text_shrink(c, tr("Choose the kind of source to add."), 592.0f, baseline(291.0f, 32.0f, th().size_small),
                th().size_small, th().note, 736.0f);
    const int count = static_cast<int>(source_types_.size());
    list.push_clip({kWindow.x - 24.0f, kWindow.y - 6.0f, kWindow.w + 48.0f, kWindow.h + 12.0f});
    const auto row_top = [&](int row)
    { return kRowsTop + static_cast<float>(row) * kRowPitch - source_add_rows_.scroll(); };
    if (count == 0)
    {
        text_block(c, tr("No source types are installed."), 592.0f,
                   baseline(kRowsTop + 10.0f, 34.0f, th().size_text), th().size_text, 34.0f, th().meta, 736.0f, 2,
                   kShrink);
    }
    for (int row = source_add_rows_.first_row(); row <= source_add_rows_.last_row(); ++row)
    {
        list.push_opacity(source_add_rows_.row_alpha(row, kRowHeight));
        plate_rest(c, row_plate(), {592.0f, row_top(row), 736.0f, kRowHeight});
        list.pop_opacity();
    }
    if (count > 0)
        plate_focus(c, row_plate(),
                    {592.0f, kRowsTop + source_add_rows_.cursor() - source_add_rows_.scroll(), 736.0f, kRowHeight}, 1.0f);
    for (int row = source_add_rows_.first_row(); row <= source_add_rows_.last_row(); ++row)
    {
        if (row < 0 || row >= count)
            continue;
        const float top = row_top(row);
        list.push_opacity(source_add_rows_.row_alpha(row, kRowHeight));
        const SourceTypeEntry &entry = source_types_[static_cast<std::size_t>(row)];
        if (entry.refused)
        {
            const float taken = text_shrink(c, tr("Refused"), 1292.0f, baseline(top + 14.0f, 38.0f, th().size_small),
                                            th().size_small, th().warning, 220.0f, Align::right);
            text_fit(c, entry.name, 628.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().value,
                     664.0f - taken - 28.0f);
            notice(c, entry.reason, 628.0f, baseline(top + 52.0f, 28.0f, th().size_small), th().size_small,
                   th().warning, 664.0f, true);
        }
        else
        {
            text_fit(c, entry.name, 628.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().value,
                     664.0f);
            notice(c, entry.type, 628.0f, baseline(top + 52.0f, 28.0f, th().size_small), th().size_small, th().meta,
                   664.0f, false);
        }
        list.pop_opacity();
    }
    list.pop_clip();
    if (source_add_rows_.count > 0 && source_add_rows_.count > kRowsShown)
        scrollbar(c, source_add_rows_, 1340.0f, kWindow.y, kWindow.h);
    const bool on_refused = source_add_rows_.selected >= 0 && source_add_rows_.selected < count &&
                            source_types_[static_cast<std::size_t>(source_add_rows_.selected)].refused;
    static constexpr Hint kAdd[] = {{Pad::cross, TR("Add")}, {Pad::circle, TR("Back")}};
    static constexpr Hint kBack[] = {{Pad::circle, TR("Back")}};
    if (on_refused)
        draw_hints(c, kBack, 1, 592.0f, kHints, th().copy, 736.0f);
    else
        draw_hints(c, kAdd, 2, 592.0f, kHints, th().copy, 736.0f);
    list.pop_transform();
    list.pop_opacity();
}

void Launcher::draw_source_form(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    list.push_transform(1.0f - 0.03f * (1.0f - open) * motion(), 960.0f, 540.0f, 0.0f,
                        (1.0f - open) * 26.0f * motion());
    glass(c, kDialog, 26.0f, th().panel.with_alpha(0.97f), th().panel_edge.with_alpha(0.66f), 1.6f);
    text_shrink(c, source_form_.editing ? tr("Edit source") : tr("Add source"), 592.0f,
                baseline(218.0f, 62.0f, th().size_display), th().size_display, th().title, 736.0f);
    text_shrink(c, source_form_.type_name, 592.0f, baseline(291.0f, 32.0f, th().size_small), th().size_small,
                th().note, 736.0f);
    const int count = static_cast<int>(source_form_rows_.count);
    list.push_clip({kWindow.x - 24.0f, kWindow.y - 6.0f, kWindow.w + 48.0f, kWindow.h + 12.0f});
    const auto row_top = [&](int row)
    { return kRowsTop + static_cast<float>(row) * kRowPitch - source_form_rows_.scroll(); };
    for (int row = source_form_rows_.first_row(); row <= source_form_rows_.last_row(); ++row)
    {
        list.push_opacity(source_form_rows_.row_alpha(row, kRowHeight));
        plate_rest(c, row_plate(), {592.0f, row_top(row), 736.0f, kRowHeight});
        list.pop_opacity();
    }
    if (count > 0)
        plate_focus(c, row_plate(),
                    {592.0f, kRowsTop + source_form_rows_.cursor() - source_form_rows_.scroll(), 736.0f, kRowHeight}, 1.0f);
    for (int row = source_form_rows_.first_row(); row <= source_form_rows_.last_row(); ++row)
    {
        if (row < 0 || row >= count)
            continue;
        const float top = row_top(row);
        list.push_opacity(source_form_rows_.row_alpha(row, kRowHeight));
        std::string label;
        std::string value;
        bool secret = false;
        bool has_value = false;
        if (row == 0)
        {
            label = tr("Name");
            value = source_form_.name;
            has_value = !value.empty();
        }
        else
        {
            const int at = row - 1;
            const SourceFieldEntry &field = source_form_.fields[static_cast<std::size_t>(at)];
            label = source_field_label(field.label);
            secret = field.secret;
            value = field.value;
            has_value = field.has_value || !value.empty();
            if (secret)
            {
                // A secret value never shows: dots stand for it.
                value = has_value ? std::string{kSecretDots} : std::string{};
                has_value = !value.empty();
            }
        }
        text_fit(c, label, 628.0f, baseline(top + 9.0f, 26.0f, th().size_small), th().size_small, th().meta,
                 664.0f);
        if (secret)
        {
            if (has_value)
                text_fit(c, value, 628.0f, baseline(top + 45.0f, 34.0f, th().size_text), th().size_text, th().value,
                         664.0f);
            else
                text_fit(c, tr("Not set"), 628.0f, baseline(top + 45.0f, 34.0f, th().size_text), th().size_text,
                         th().meta, 664.0f);
        }
        else if (!value.empty())
            text_fit(c, value, 628.0f, baseline(top + 45.0f, 34.0f, th().size_text), th().size_text, th().value,
                     664.0f);
        else
            text_fit(c, tr("Not set"), 628.0f, baseline(top + 45.0f, 34.0f, th().size_text), th().size_text, th().meta,
                     664.0f);
        list.pop_opacity();
    }
    list.pop_clip();
    if (count > kRowsShown)
        scrollbar(c, source_form_rows_, 1340.0f, kWindow.y, kWindow.h);
    if (!message_.empty())
        notice(c, message_, 592.0f, kHints + 7.0f, th().size_small,
               message_warning_ ? th().warning : th().accent_pale, 736.0f, message_warning_);
    else if (source_form_.editing)
    {
        static constexpr Hint kEdit[] = {{Pad::cross, TR("Edit")},
                                         {Pad::triangle, TR("Save")},
                                         {Pad::square, TR("Remove")},
                                         {Pad::circle, TR("Back")}};
        draw_hints(c, kEdit, 4, 592.0f, kHints, th().copy, 736.0f);
    }
    else
    {
        static constexpr Hint kAdd[] = {
            {Pad::cross, TR("Edit")}, {Pad::triangle, TR("Save")}, {Pad::circle, TR("Back")}};
        draw_hints(c, kAdd, 3, 592.0f, kHints, th().copy, 736.0f);
    }
    list.pop_transform();
    list.pop_opacity();
}

void Launcher::draw_sources(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    const bool editing = services_.source_editing();
    list.push_opacity(open);
    list.push_transform(1.0f - 0.03f * (1.0f - open) * motion(), 960.0f, 540.0f, 0.0f,
                        (1.0f - open) * 26.0f * motion());
    glass(c, kDialog, 26.0f, th().panel.with_alpha(0.97f), th().panel_edge.with_alpha(0.66f), 1.6f);
    text_shrink(c, tr("Downloads"), 592.0f, baseline(218.0f, 62.0f, th().size_display), th().size_display, th().title,
                736.0f);
    text_shrink(c, tr("Games on your network, downloaded when you play them."), 592.0f,
                baseline(291.0f, 32.0f, th().size_small), th().size_small, th().note, 736.0f);
    if (editing)
        text_shrink(c, tr("Your sources, in priority order. A game downloads from the first source that has it."),
                    592.0f, baseline(326.0f, 30.0f, th().size_small), th().size_small, th().meta, 736.0f);
    else if (sources_.configured)
        text_shrink(c, fill(tr("Downloads need an FTP server running on the console, on port {0}."),
                            {std::to_string(sources_.ftp_port)}),
                    592.0f, baseline(326.0f, 30.0f, th().size_small), th().size_small, th().meta, 736.0f);

    if (!sources_.configured && !editing)
    {
        // How to set up a source: a file, as with the keys, here with a RomM server (README).
        text_block(c,
                   fill(tr("No download source is set up. Save a file named {0} that lists your sources, as this one "
                           "does with a RomM server, then open this menu again. Downloads need an FTP server running "
                           "on the console, on port {1}."),
                        {sources_.setup_file, std::to_string(sources_.ftp_port)}),
                   592.0f, baseline(332.0f, 34.0f, th().size_text), th().size_text, 34.0f, th().body, 736.0f, 5,
                   kShrink);
        if (!sources_.error.empty())
            notice_block(c, sources_.error, 592.0f, baseline(508.0f, 30.0f, th().size_small), th().size_small, 28.0f,
                         th().warning, 736.0f, 2, true);
        list.bordered_rect({592.0f, 570.0f, 736.0f, 202.0f}, 14.0f, th().inset.with_alpha(0.75f), 1.0f,
                           th().row_edge.with_alpha(0.6f));
        static constexpr const char *kExample[] = {"{ \"sources\": [",
                                                   "    { \"type\": \"romm\", \"name\": \"Home\",",
                                                   "      \"url\": \"http://192.168.1.20:3000\",",
                                                   "      \"token\": \"rmm_...\" }",
                                                   "] }"};
        for (int i = 0; i < 5; ++i)
            text(c, kExample[i], 620.0f, baseline(588.0f + 34.0f * static_cast<float>(i), 34.0f, th().size_small),
                 th().size_small, th().accent_pale);
        static constexpr Hint kBack[] = {{Pad::circle, TR("Back")}};
        draw_hints(c, kBack, 1, 592.0f, kHints, th().copy, 736.0f);
        list.pop_transform();
        list.pop_opacity();
        return;
    }

    const int sources = static_cast<int>(sources_.list.size());
    const int first_queue = sources + (editing ? 1 : 0);
    list.push_clip({kWindow.x - 24.0f, kWindow.y - 6.0f, kWindow.w + 48.0f, kWindow.h + 12.0f});
    const auto row_top = [&](int row)
    { return kRowsTop + static_cast<float>(row) * kRowPitch - source_rows_.scroll(); };
    for (int row = source_rows_.first_row(); row <= source_rows_.last_row(); ++row)
    {
        list.push_opacity(source_rows_.row_alpha(row, kRowHeight));
        plate_rest(c, row_plate(), {592.0f, row_top(row), 736.0f, kRowHeight});
        list.pop_opacity();
    }
    plate_focus(c, row_plate(),
                {592.0f, kRowsTop + source_rows_.cursor() - source_rows_.scroll(), 736.0f, kRowHeight}, 1.0f);
    for (int row = source_rows_.first_row(); row <= source_rows_.last_row(); ++row)
    {
        const float top = row_top(row);
        list.push_opacity(source_rows_.row_alpha(row, kRowHeight));
        if (row < sources)
        {
            // A source: its name and state, where it is under it.
            const SourceInfo &source = sources_.list[static_cast<std::size_t>(row)];
            const bool warning = !source.online && !source.refreshing && !source.error.empty();
            const std::string state =
                source.refreshing ? std::string{tr("Reading...")} :
                source.online     ? fill(source.games == 1 ? tr("{0} game") : tr("{0} games"), {std::to_string(source.games)}) :
                warning           ? std::string{tr("Not reachable")} :
                                    std::string{tr("Not connected yet")};
            const float taken = text_shrink(c, state, 1292.0f, baseline(top + 14.0f, 38.0f, th().size_small), th().size_small,
                                            warning ? th().warning : th().accent_pale, 300.0f, Align::right);
            if (editing)
            {
                const std::string heading = fill(tr("{0}. {1}"),
                                                 {std::to_string(row + 1), source.name});
                text_fit(c, heading, 628.0f, baseline(top + 10.0f, 36.0f, th().size_text), th().size_text, th().value,
                         664.0f - taken - 28.0f);
                std::string details;
                if (row == 0)
                    details = std::string{tr("Default")} + "  ·  ";
                details += source.type_name.empty() ? std::string{source.type} : source.type_name;
                if (!source.address.empty())
                    details += "  ·  " + source.address;
                notice(c, details, 628.0f, baseline(top + 46.0f, 24.0f, th().size_small), th().size_small, th().meta,
                       664.0f, false);
                if (!source.error.empty())
                    notice(c, source.error, 628.0f, baseline(top + 70.0f, 22.0f, th().size_small), th().size_small,
                           th().warning, 664.0f, true);
            }
            else
            {
                text_fit(c, source.name, 628.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().value,
                         664.0f - taken - 28.0f);
                notice(c, warning ? source.error : source.address, 628.0f, baseline(top + 52.0f, 28.0f, th().size_small),
                       th().size_small, warning ? th().warning : th().meta, 664.0f, warning);
            }
            list.pop_opacity();
            continue;
        }
        if (editing && row == sources)
        {
            text_fit(c, std::string{"+ "} + tr("Add a source"), 628.0f, baseline(top + 26.0f, 38.0f, th().size_text),
                     th().size_text, th().accent_pale, 664.0f);
            list.pop_opacity();
            continue;
        }
        // The queue is read again in other places too: a row it no longer has stays empty until the
        // rows follow it.
        if (row - first_queue >= static_cast<int>(source_queue_size()) || row < first_queue)
        {
            list.pop_opacity();
            continue;
        }
        const Download &download = downloads_[static_cast<std::size_t>(row - first_queue)];
        std::string detail;
        Color tone = th().meta;
        switch (download.state)
        {
        case DownloadState::queued:
            detail = fill(tr("Queued, from {0}"), {download.source});
            break;
        case DownloadState::downloading:
            detail = downloads_rules::BytesLabel(download.done) + " / " + downloads_rules::BytesLabel(download.total);
            if (download.rate > 0)
                detail += "  ·  " + downloads_rules::RateLabel(download.rate);
            tone = th().accent_pale;
            break;
        case DownloadState::verifying:
            tone = th().accent_pale;
            break;
        case DownloadState::failed:
            detail = download.error;
            tone = th().warning;
            break;
        }
        const bool moving = download.state == DownloadState::downloading || download.state == DownloadState::verifying;
        const float right =
            moving ? text(c,
                          download.state == DownloadState::verifying ? fill(tr("Checking {0}"), {percent_of(download)}) :
                                                                       percent_of(download),
                          1292.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().accent_pale,
                          Align::right) :
                     0.0f;
        text_fit(c, download.name, 628.0f, baseline(top + 14.0f, 38.0f, th().size_text), th().size_text, th().value,
                 664.0f - right - 28.0f);
        if (moving)
            progress_bar(list, {628.0f, top + 62.0f, 664.0f, 6.0f}, share(download), th().accent);
        else
            notice(c, detail, 628.0f, baseline(top + 52.0f, 28.0f, th().size_small), th().size_small, tone, 664.0f,
                   download.state == DownloadState::failed);
        list.pop_opacity();
    }
    list.pop_clip();
    scrollbar(c, source_rows_, 1340.0f, kWindow.y, kWindow.h);
    if (downloads_.empty() && sources + (editing ? 1 : 0) < kRowsShown)
        text_block(c, tr("No downloads. In the Library, Square puts a game from a source in the queue."), 592.0f,
                   baseline(kRowsTop + kRowPitch * static_cast<float>(sources + (editing ? 1 : 0)) + 10.0f, 30.0f,
                            th().size_small),
                   th().size_small, 30.0f, th().meta, 736.0f, 2, kShrink);

    // "Reading the game lists..." stands while they are read; what came of them, as any other
    // message, for a few seconds.
    if (!message_.empty() && (lists_asked_ || message_age_ < kMessageSeconds))
    {
        notice(c, message_, 592.0f, kHints + 7.0f, th().size_small,
               message_warning_ ? th().warning : th().accent_pale, 736.0f, message_warning_);
    }
    else if (source_rows_.selected < sources)
    {
        if (editing)
        {
            static constexpr Hint kSource[] = {{Pad::cross, TR("Edit")},
                                               {Pad::l1, TR("Move up")},
                                               {Pad::r1, TR("Move down")},
                                               {Pad::triangle, TR("Test")},
                                               {Pad::square, TR("Read the lists again")},
                                               {Pad::circle, TR("Back")}};
            draw_hints(c, kSource, 6, 592.0f, kHints, th().copy, 736.0f);
        }
        else
        {
            static constexpr Hint kList[] = {{Pad::cross, TR("Read the lists again")}, {Pad::circle, TR("Back")}};
            draw_hints(c, kList, 2, 592.0f, kHints, th().copy, 736.0f);
        }
    }
    else if (editing && source_rows_.selected == sources)
    {
        static constexpr Hint kAdd[] = {{Pad::cross, TR("Add a source")}, {Pad::circle, TR("Back")}};
        draw_hints(c, kAdd, 2, 592.0f, kHints, th().copy, 736.0f);
    }
    else
    {
        const int at = source_rows_.selected - first_queue;
        const bool failed = at >= 0 && at < static_cast<int>(source_queue_size()) &&
                            downloads_[static_cast<std::size_t>(at)].state == DownloadState::failed;
        static constexpr Hint kFailed[] = {
            {Pad::cross, TR("Try again")}, {Pad::square, TR("Cancel download")}, {Pad::circle, TR("Back")}};
        static constexpr Hint kQueued[] = {{Pad::square, TR("Cancel download")}, {Pad::circle, TR("Back")}};
        if (failed)
            draw_hints(c, kFailed, 3, 592.0f, kHints, th().copy, 736.0f);
        else
            draw_hints(c, kQueued, 2, 592.0f, kHints, th().copy, 736.0f);
    }
    list.pop_transform();
    list.pop_opacity();
}

// ---------------------------------------------------------------- A game on a network share, read before it starts

void Launcher::begin_prepare(const std::string &file, const std::string &title, const std::string &cover)
{
    // A reading that was cancelled may still be going (a big folder cannot be cut halfway): it is waited for.
    if (prepare_.valid())
    {
        say(tr("The reading you cancelled is still ending. Its files are kept; try again in a moment."), true);
        cue(Cue::error);
        return;
    }
    prepare_file_ = file;
    prepare_title_ = title;
    prepare_cover_ = cover;
    prepare_time_ = 0.0f;
    prepare_stop_ = false;
    prepare_folders_ = 0;
    prepare_files_ = 0;
    prepare_expected_ = 0;
    try
    {
        prepare_ = std::async(std::launch::async, [this] {
            return services_.prepare_game(prepare_file_, prepare_stop_, prepare_folders_, prepare_files_, prepare_expected_);
        });
    }
    catch (const std::exception &)
    {
        launch_game(file, title, cover); // it is read as the game asks
        return;
    }
    modal_ = modal_shown_ = Modal::preparing;
    message_.clear();
    cue(Cue::modal_open);
}

void Launcher::update_prepare(float dt)
{
    if (!prepare_.valid())
        return;
    prepare_time_ += dt;
    if (prepare_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    bool done = false;
    try
    {
        done = prepare_.get();
    }
    catch (const std::exception &)
    {
        done = true; // the game is started anyway: what is wrong shows there
    }
    const bool open = modal_ == Modal::preparing;
    if (open)
        modal_ = Modal::none;
    if (done && !prepare_stop_ && selected_game_.empty())
        launch_game(prepare_file_, prepare_title_, prepare_cover_);
    else if (open)
        cue(Cue::modal_close);
}

void Launcher::draw_prepare(Canvas &c, float open)
{
    gfx::DrawList &list = c.list;
    list.push_opacity(open);
    list.push_transform(1.0f - 0.04f * (1.0f - open) * motion(), kCenterX, 540.0f, 0.0f, (1.0f - open) * 30.0f * motion());
    glass(c, kPanel, 28.0f, th().panel.with_alpha(0.97f), th().accent.with_alpha(0.38f), 1.8f);
    const auto centred = [&](std::string_view value, float top, float line, float size, Color color)
    { text_shrink(c, value, kCenterX, baseline(top, line, size), size, color, kPanel.w - 96.0f, Align::center); };

    // The game's cover in a ring that turns while its folders are read.
    list.circle(kCenterX, kRingY, kRingRadius - kRingWidth, th().base.with_alpha(0.55f));
    list.ring(kCenterX, kRingY, kRingRadius, kRingWidth, th().panel_edge.with_alpha(0.22f));
    arc(list, kCenterX, kRingY, kRingRadius, kRingWidth, prepare_time_ * 4.2f,
        kPi * (0.55f + 0.45f * std::sin(prepare_time_ * 2.1f)), th().accent);
    const float art = (kRingRadius - kRingWidth) * 2.0f * 0.70710678f;
    cover(c, prepare_cover_, {kCenterX - art * 0.5f, kRingY - art * 0.5f, art, art}, 12.0f);

    centred(prepare_title_, 506.0f, 46.0f, th().size_heading, th().title);
    centred(tr("Reading the game's files from the server"), 560.0f, 32.0f, th().size_text, th().value);

    // The length is known when an earlier reading of this game wrote it down: the bar fills and the time left is
    // estimated from the pace so far. Otherwise a bar that goes back and forth, and what has been seen.
    const Rect track{kPanel.x + 96.0f, 618.0f, kPanel.w - 192.0f, 8.0f};
    const unsigned seen = prepare_files_.load(), expected = prepare_expected_.load();
    const float amount = expected > 0 ? std::min(0.99f, static_cast<float>(seen) / static_cast<float>(expected)) : 0.0f;
    progress_bar(list, track, amount, th().accent);
    if (expected == 0)
    {
        const float segment = track.w * 0.28f;
        const float place = 0.5f - 0.5f * std::cos(prepare_time_ * 2.4f);
        list.rounded_rect({track.x + (track.w - segment) * place, track.y, segment, track.h}, 4.0f, th().accent);
    }
    const int seconds = static_cast<int>(prepare_time_);
    char clock[16];
    std::snprintf(clock, sizeof(clock), "%d:%02d", seconds / 60, seconds % 60);
    std::string left = tr("Estimating the time");
    if (expected > 0 && seen > 200 && prepare_time_ > 3.0f && seen < expected)
    {
        const int whole = std::max(1, static_cast<int>(std::ceil(prepare_time_ * static_cast<double>(expected - seen) /
                                                                 static_cast<double>(seen))));
        left = whole < 90 ? fill(tr("About {0} s left"), {std::to_string(whole)}) :
                            fill(tr("About {0} min left"), {std::to_string((whole + 59) / 60)});
    }
    centred(fill(tr("{0} folders, {1} files"), {std::to_string(prepare_folders_.load()), std::to_string(seen)}) +
                "  ·  " + clock + "  ·  " + left,
            642.0f, 32.0f, th().size_small, th().accent_pale);
    centred(tr("Only the first time takes long: the next start is at once."), 690.0f, 30.0f, th().size_small, th().copy);

    static constexpr Hint kHintsRunning[] = {{Pad::circle, TR("Cancel")}};
    draw_hints(c, kHintsRunning, 1, kPanel.x + 52.0f, kPanel.y + kPanel.h - 54.0f, th().copy, kPanel.w - 104.0f);
    list.pop_transform();
    list.pop_opacity();
}

// ---------------------------------------------------------------- Downloads screen

namespace
{

constexpr Rect kDownloadsList{108.0f, 188.0f, 820.0f, 720.0f};
constexpr Rect kDownloadsWindow{138.0f, 292.0f, 760.0f, 518.0f};
constexpr Rect kDownloadsDetail{960.0f, 188.0f, 744.0f, 720.0f};
constexpr float kDownloadsTabsY = 226.0f;
constexpr float kDownloadsPitch = 88.0f;
constexpr float kDownloadsRowHeight = 78.0f;
constexpr int kDownloadsRowsShown = 5;
constexpr int kDownloadsTabCount = 3;

const char *tab_name(downloads_rules::Tab tab)
{
    switch (tab)
    {
    case downloads_rules::Tab::active:
        return tr("Active");
    case downloads_rules::Tab::finished:
        return tr("Finished");
    case downloads_rules::Tab::failed:
        return tr("Failed");
    }
    return "";
}

std::string download_status(const Download &download)
{
    switch (download.state)
    {
    case DownloadState::queued:
        return download.paused ? std::string{tr("Paused")} : std::string{tr("Queued")};
    case DownloadState::downloading:
        return percent_of(download);
    case DownloadState::verifying:
        return fill(tr("Checking {0}"), {percent_of(download)});
    case DownloadState::failed:
        return std::string{tr("Failed")};
    }
    return {};
}

std::string eta_label(const Download &download)
{
    const std::uint64_t seconds = downloads_rules::EtaSeconds(download.done, download.total, download.rate);
    if (seconds == 0)
        return std::string{tr("Time left not known")};
    return seconds < 90 ? fill(tr("About {0} s left"), {std::to_string(seconds)}) :
                          fill(tr("About {0} min left"), {std::to_string((seconds + 59) / 60)});
}

} // namespace

std::vector<std::size_t> Launcher::downloads_shown() const
{
    std::vector<std::size_t> shown;
    if (downloads_tab_ == downloads_rules::Tab::finished)
    {
        for (std::size_t i = 0; i < finished_.size(); ++i)
            shown.push_back(i);
        return shown;
    }
    for (std::size_t i = 0; i < downloads_.size(); ++i)
        if (downloads_rules::TabOf(downloads_[i].state == DownloadState::failed, false) == downloads_tab_)
            shown.push_back(i);
    return shown;
}

void Launcher::refresh_downloads(const std::string &key)
{
    downloads_ = services_.downloads();
    finished_ = services_.finished_downloads();
    const std::vector<std::size_t> shown = downloads_shown();
    const int count = static_cast<int>(shown.size());
    int row = downloads_rows_.selected;
    if (!key.empty() && downloads_tab_ != downloads_rules::Tab::finished)
        for (std::size_t i = 0; i < shown.size(); ++i)
            if (downloads_[shown[i]].key == key)
                row = static_cast<int>(i);
    if (!key.empty() || count != downloads_rows_.count)
        downloads_rows_.reset(count, std::clamp(row, 0, std::max(0, count - 1)));
}

void Launcher::open_downloads()
{
    downloads_tab_ = downloads_rules::Tab::active;
    downloads_rows_.visible = kDownloadsRowsShown;
    downloads_rows_.pitch = kDownloadsPitch;
    refresh_downloads({});
    downloads_rows_.reset(static_cast<int>(downloads_shown().size()), 0);
    open(Screen::downloads, true);
}

void Launcher::move_waiting_download(int delta)
{
    const std::vector<std::size_t> shown = downloads_shown();
    if (shown.empty())
        return;
    const std::size_t index = shown[static_cast<std::size_t>(downloads_rows_.selected)];
    std::vector<bool> waiting(downloads_.size());
    for (std::size_t i = 0; i < downloads_.size(); ++i)
        waiting[i] = downloads_[i].state == DownloadState::queued;
    const int target = downloads_rules::MoveTarget(waiting, static_cast<int>(index), delta);
    if (target < 0)
    {
        cue(Cue::error);
        return;
    }
    const std::string key = downloads_[index].key;
    const bool moved = services_.move_download(key, target);
    refresh_downloads(key);
    say(!moved ? tr("Could not change the download. Please try again.") :
                 delta < 0 ? tr("Download moved up.") : tr("Download moved down."),
        !moved);
    cue(moved ? Cue::focus : Cue::error);
}

void Launcher::press_downloads(Key key)
{
    const std::vector<std::size_t> shown = downloads_shown();
    const int count = static_cast<int>(shown.size());
    switch (key)
    {
    case Key::circle:
        open(Screen::home, false);
        return;
    case Key::left:
    case Key::right:
    {
        const int step = key == Key::right ? 1 : kDownloadsTabCount - 1;
        downloads_tab_ = static_cast<downloads_rules::Tab>((static_cast<int>(downloads_tab_) + step) % kDownloadsTabCount);
        downloads_rows_.reset(static_cast<int>(downloads_shown().size()), 0);
        cue(Cue::focus);
        return;
    }
    case Key::up:
    case Key::down:
        if (downloads_rows_.move(key == Key::down ? 1 : -1))
            cue(Cue::focus);
        return;
    case Key::l1:
    case Key::r1:
        if (downloads_tab_ == downloads_rules::Tab::active)
            move_waiting_download(key == Key::l1 ? -1 : 1);
        return;
    case Key::cross:
    case Key::square:
    case Key::triangle:
        break;
    default:
        return;
    }
    if (count == 0 || downloads_tab_ == downloads_rules::Tab::finished)
        return;
    const Download download = downloads_[shown[static_cast<std::size_t>(downloads_rows_.selected)]];
    if (key == Key::square)
    {
        const bool cancelled = services_.cancel_download(download.key);
        refresh_downloads({});
        say(cancelled ? tr("Download cancelled.") : tr("Could not cancel the download."), !cancelled);
        cue(cancelled ? Cue::back : Cue::error);
        return;
    }
    if (downloads_tab_ == downloads_rules::Tab::active)
    {
        if (key != Key::cross)
            return;
        const bool resume = download.paused;
        const bool changed = resume ? services_.resume_download(download.key) : services_.pause_download(download.key);
        refresh_downloads(download.key);
        say(!changed ? tr("Could not change the download. Please try again.") :
                       resume ? tr("Download resumed.") : tr("Download paused."),
            !changed);
        cue(changed ? Cue::toggle : Cue::error);
        return;
    }
    if (key == Key::cross)
    {
        const bool again = services_.retry_download(download.key);
        refresh_downloads(download.key);
        say(again ? tr("Trying again.") : tr("Could not change the download. Please try again."), !again);
        cue(again ? Cue::select : Cue::error);
        return;
    }
    if (key == Key::triangle)
    {
        if (!download.other_source)
        {
            cue(Cue::error);
            return;
        }
        const bool moved = services_.retry_from_other_source(download.key);
        refresh_downloads(download.key);
        say(moved ? tr("Trying from another source.") : tr("Could not change the download. Please try again."), !moved);
        cue(moved ? Cue::select : Cue::error);
    }
}

void Launcher::draw_downloads(Canvas &c)
{
    gfx::DrawList &list = c.list;
    const std::vector<std::size_t> shown = downloads_shown();
    const int count = static_cast<int>(shown.size());
    const bool finished_tab = downloads_tab_ == downloads_rules::Tab::finished;
    const int selected = std::clamp(downloads_rows_.selected, 0, std::max(0, count - 1));
    draw_frame(c, tr("Downloads"), tr("Pause, resume and order the games that download"));

    glass(c, kDownloadsList, 26.0f, th().panel.with_alpha(0.80f), th().panel_edge.with_alpha(0.55f));
    for (int i = 0; i < kDownloadsTabCount; ++i)
    {
        const auto tab = static_cast<downloads_rules::Tab>(i);
        const bool current = tab == downloads_tab_;
        const float x = kDownloadsWindow.x + static_cast<float>(i) * 250.0f;
        text(c, tab_name(tab), x, baseline(kDownloadsTabsY, 34.0f, th().size_text), th().size_text,
             current ? th().title : th().meta, Align::left);
        if (current)
            list.rounded_rect({x, kDownloadsTabsY + 14.0f, 110.0f, 3.0f}, 1.5f, th().accent);
    }
    list.rounded_rect({kDownloadsWindow.x, kDownloadsTabsY + 24.0f, kDownloadsWindow.w, 1.0f}, 0.0f,
                      th().divider.with_alpha(0.9f));

    list.push_clip({kDownloadsWindow.x - 24.0f, kDownloadsWindow.y - 6.0f, kDownloadsWindow.w + 48.0f,
                    kDownloadsWindow.h + 12.0f});
    const auto row_rect = [&](int row) -> Rect
    {
        return {kDownloadsWindow.x, kDownloadsWindow.y + static_cast<float>(row) * kDownloadsPitch - downloads_rows_.scroll(),
                kDownloadsWindow.w, kDownloadsRowHeight};
    };
    if (count == 0)
        text(c, tr("Nothing here yet."), kDownloadsWindow.x + kDownloadsWindow.w * 0.5f,
             baseline(kDownloadsWindow.y + 180.0f, 34.0f, th().size_text), th().size_text, th().meta, Align::center);
    for (int row = downloads_rows_.first_row(); row <= downloads_rows_.last_row() && row < count; ++row)
    {
        list.push_opacity(downloads_rows_.row_alpha(row, kDownloadsRowHeight));
        plate_rest(c, list_plate(), row_rect(row));
        list.pop_opacity();
    }
    if (count > 0)
        plate_focus(c, list_plate(),
                    {kDownloadsWindow.x, kDownloadsWindow.y + downloads_rows_.cursor() - downloads_rows_.scroll(),
                     kDownloadsWindow.w, kDownloadsRowHeight},
                    1.0f);
    for (int row = downloads_rows_.first_row(); row <= downloads_rows_.last_row() && row < count; ++row)
    {
        const Rect r = row_rect(row);
        const std::size_t index = shown[static_cast<std::size_t>(row)];
        list.push_opacity(downloads_rows_.row_alpha(row, kDownloadsRowHeight));
        if (finished_tab)
        {
            const FinishedDownload &done = finished_[index];
            text_fit(c, done.name, r.x + 24.0f, baseline(r.y + 10.0f, 36.0f, th().size_text), th().size_text,
                     th().value, r.w - 48.0f);
            text_fit(c, done.source + "  ·  " + downloads_rules::BytesLabel(done.size), r.x + 24.0f,
                     baseline(r.y + 46.0f, 26.0f, th().size_small), th().size_small, th().meta, r.w - 48.0f);
        }
        else
        {
            const Download &download = downloads_[index];
            const bool failed = download.state == DownloadState::failed;
            text_fit(c, download.name, r.x + 24.0f, baseline(r.y + 10.0f, 36.0f, th().size_text), th().size_text,
                     th().value, r.w - 48.0f);
            const std::string detail = failed ? download.error : fill(tr("Queued, from {0}"), {download.source});
            text_fit(c, download_status(download) + "  ·  " + (failed ? detail : download.source),
                     r.x + 24.0f, baseline(r.y + 46.0f, 26.0f, th().size_small), th().size_small,
                     failed ? th().warning : th().meta, r.w - 48.0f);
        }
        list.pop_opacity();
    }
    list.pop_clip();

    glass(c, kDownloadsDetail, 26.0f, th().panel.with_alpha(0.80f), th().panel_edge.with_alpha(0.55f));
    if (count > 0)
    {
        const std::size_t index = shown[static_cast<std::size_t>(selected)];
        const float x = kDownloadsDetail.x + 40.0f;
        const float w = kDownloadsDetail.w - 80.0f;
        const float top = kDownloadsDetail.y + 60.0f;
        if (finished_tab)
        {
            const FinishedDownload &done = finished_[index];
            text_shrink(c, done.name, x, baseline(top, 60.0f, th().size_heading), th().size_heading, th().title, w);
            text_fit(c, done.source, x, baseline(top + 80.0f, 36.0f, th().size_text), th().size_text, th().value, w);
            text_fit(c, downloads_rules::BytesLabel(done.size), x, baseline(top + 120.0f, 30.0f, th().size_small),
                     th().size_small, th().meta, w);
        }
        else
        {
            const Download &download = downloads_[index];
            const bool failed = download.state == DownloadState::failed;
            const bool moving =
                download.state == DownloadState::downloading || download.state == DownloadState::verifying;
            text_shrink(c, download.name, x, baseline(top, 60.0f, th().size_heading), th().size_heading, th().title, w);
            text_fit(c, download_status(download), x, baseline(top + 80.0f, 36.0f, th().size_text), th().size_text,
                     failed ? th().warning : th().accent_pale, w);
            if (moving)
                progress_bar(list, {x, top + 130.0f, w, 14.0f}, share(download), th().accent);
            if (failed)
                notice(c, download.error, x, baseline(top + 180.0f, 26.0f, th().size_small), th().size_small,
                       th().warning, w, true);
            if (download.state == DownloadState::downloading)
            {
                text_fit(c, downloads_rules::BytesLabel(download.done) + " / " + downloads_rules::BytesLabel(download.total),
                         x, baseline(top + 180.0f, 30.0f, th().size_small), th().size_small, th().meta, w);
                text_fit(c, download.rate > 0 ? downloads_rules::RateLabel(download.rate) : std::string{tr("Speed not known")},
                         x, baseline(top + 220.0f, 30.0f, th().size_small), th().size_small, th().meta, w);
                text_fit(c, eta_label(download), x, baseline(top + 260.0f, 30.0f, th().size_small), th().size_small,
                         th().meta, w);
            }
            text_fit(c, fill(tr("From {0}"), {download.source}), x, baseline(top + 320.0f, 30.0f, th().size_small),
                     th().size_small, th().copy, w);
        }
    }

    std::vector<Hint> hints{{Pad::updown, TR("Select")}, {Pad::leftright, TR("Tabs")}};
    if (count > 0 && downloads_tab_ == downloads_rules::Tab::active)
    {
        const Download &download = downloads_[shown[static_cast<std::size_t>(selected)]];
        hints.push_back({Pad::cross, download.paused ? TR("Resume") : TR("Pause")});
        hints.push_back({Pad::l1, TR("Reorder"), Pad::r1});
        hints.push_back({Pad::square, TR("Cancel")});
    }
    else if (count > 0 && downloads_tab_ == downloads_rules::Tab::failed)
    {
        const Download &download = downloads_[shown[static_cast<std::size_t>(selected)]];
        hints.push_back({Pad::cross, TR("Retry")});
        if (download.other_source)
            hints.push_back({Pad::triangle, TR("Retry from another source")});
        hints.push_back({Pad::square, TR("Cancel")});
    }
    hints.push_back({Pad::circle, TR("Back")});
    draw_footer(c, hints.data(), static_cast<int>(hints.size()));
}

} // namespace pe::ui
