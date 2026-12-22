// SPDX-License-Identifier: GPL-3.0-or-later
// The watch mode of the tile filter (spec #195, issue #241): the sync step of #240 repeated on the poll
// schedule, and a reconcile tick that runs apply-once on the cached matrix through the reconcile ledger
// of visibility_reconcile.h. The sentinel file of apply-once stops the loop.
#pragma once
#include "sync_once.h"

#include <cstddef>
#include <cstdint>
#include <functional>

namespace Eden::TileFilter {

// The loop sleeps at most this long, so the sentinel stops it within about one second.
inline constexpr std::int64_t kWatchSentinelPollMs = 1000;

// A monotonic clock in milliseconds, and a sleep of the given milliseconds.
using WatchClockFn = std::function<std::int64_t()>;
using WatchSleepFn = std::function<void(std::int64_t ms)>;

struct WatchContext {
    // The context of each sync step. jitter_permille and gate are set by the loop.
    SyncContext sync;
    WatchClockFn now_ms;
    WatchSleepFn sleep_ms;
    // Each poll draws its jitter from this seed and the number of the poll.
    std::uint64_t jitter_seed = 0;
    // EDEN_VISIBILITY_RECONCILE: run the reconcile tick and pass the ledger to every apply-once.
    bool reconcile = false;
    // Issue #252: called after each apply that exits 0, a sync step or a reconcile tick. The autoload
    // start resets its failed-start counter on the first call. Empty means no call.
    std::function<void()> on_good_apply;
};

struct WatchResult {
    int syncs = 0;
    int ticks = 0;
    // The rows the ledger stopped writing (persistent conflicts) when the loop exits.
    std::size_t conflicts = 0;
    bool stopped_by_sentinel = false;
    int exit_code = 0;
};

// Runs until the sentinel file exists in the output directory, then prints and logs one line
// TILE_FILTER watch result=stopped_by_sentinel.
WatchResult RunWatch(const WatchContext& context);

} // namespace Eden::TileFilter
