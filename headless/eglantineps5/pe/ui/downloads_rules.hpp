// EglantinePS5 - The Downloads screen's rules: which tab an item is on, its percent, time left and
// labels, and where a waiting item can move. Plain values only, so the host check
// (tools/check-launcher-downloads.cpp) builds them without the launcher.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pe::ui::downloads_rules
{

enum class Tab : std::uint8_t
{
    active,
    finished,
    failed,
};

// A failed item is on Failed, a finished one on Finished, every other item on Active.
inline Tab TabOf(bool failed, bool finished)
{
    if (failed)
        return Tab::failed;
    return finished ? Tab::finished : Tab::active;
}

// Whole percent of a download; 0 when its total is not known.
inline int Percent(std::uint64_t done, std::uint64_t total)
{
    if (total == 0)
        return 0;
    if (done >= total)
        return 100;
    return static_cast<int>(done * 100 / total);
}

// Seconds left at the smoothed rate; 0 when the rate or the total is not known, or nothing is left.
inline std::uint64_t EtaSeconds(std::uint64_t done, std::uint64_t total, std::uint64_t rate)
{
    if (rate == 0 || total == 0 || done >= total)
        return 0;
    const std::uint64_t left = total - done;
    return (left + rate - 1) / rate;
}

// The queue index a waiting item moves to: the nearest waiting item above it (delta -1) or below
// it (delta 1). waiting holds one flag per queue item. -1 when the item is not waiting or no
// waiting item is there.
inline int MoveTarget(const std::vector<bool> &waiting, int index, int delta)
{
    const int count = static_cast<int>(waiting.size());
    if (index < 0 || index >= count || !waiting[static_cast<std::size_t>(index)])
        return -1;
    const int step = delta < 0 ? -1 : 1;
    for (int at = index + step; at >= 0 && at < count; at += step)
        if (waiting[static_cast<std::size_t>(at)])
            return at;
    return -1;
}

// The queue starts a waiting item only when the player has not paused it and it has not failed.
inline bool CanStep(bool paused, bool failed)
{
    return !paused && !failed;
}

// With the queue-only Library on, a game that is only on a download source leaves the Library
// unless it is in the queue.
inline bool LibraryKeeps(bool queue_only, bool remote, bool queued)
{
    return !queue_only || !remote || queued;
}

// With the queue-only Library on, Triangle on a queued row opens the Downloads screen.
inline bool QueuedRowOpensDownloads(bool queue_only, bool queued, bool downloads_screen)
{
    return queue_only && queued && downloads_screen;
}

// Retry from another source needs a source other than the failed one.
inline bool HasOtherSource(const std::vector<std::string> &sources, const std::string &failed)
{
    for (const std::string &source : sources)
        if (source != failed)
            return true;
    return false;
}

// A size in GB or MB, as the screens show it.
inline std::string BytesLabel(std::uint64_t bytes)
{
    char text[32];
    if (bytes >= (1ull << 30))
        std::snprintf(text, sizeof(text), "%.1f GB", static_cast<double>(bytes) / 1073741824.0);
    else
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / 1048576.0);
    return text;
}

// A download's speed, in MB/s or KB/s.
inline std::string RateLabel(std::uint64_t bytes_per_second)
{
    char text[32];
    if (bytes_per_second >= (1ull << 20))
        std::snprintf(text, sizeof(text), "%.1f MB/s", static_cast<double>(bytes_per_second) / 1048576.0);
    else
        std::snprintf(text, sizeof(text), "%.0f KB/s", static_cast<double>(bytes_per_second) / 1024.0);
    return text;
}

} // namespace pe::ui::downloads_rules
