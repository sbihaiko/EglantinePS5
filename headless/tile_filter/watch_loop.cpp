// SPDX-License-Identifier: GPL-3.0-or-later
#include "watch_loop.h"
#include "tile_files.h"
#include "../visibility_matrix.h"
#include "../visibility_poll.h"
#include "../visibility_reconcile.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace Eden::TileFilter {
namespace {

namespace VP = Eden::VisibilityPoll;
namespace VR = Eden::VisibilityReconcile;

bool SentinelPresent(const std::string& output_dir) {
    struct stat info {};
    return stat((output_dir + "/" + kApplySentinelFile).c_str(), &info) == 0;
}

// Prints the line and appends it to the apply log, as the apply-once commands do.
void Report(const std::string& output_dir, const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    std::FILE* file = std::fopen((output_dir + "/" + kApplyLogFile).c_str(), "ab");
    if (file == nullptr)
        return;
    std::fprintf(file, "%s\n", line.c_str());
    std::fclose(file);
}

// The suffix of the next operation id: the process id and the batch number of this loop. Two batches in
// the same second, or two runs of the loop in the same second, keep two ids.
std::string NextOperationSuffix(std::uint64_t& batch) {
    return std::to_string(static_cast<long long>(getpid())) + "-" + std::to_string(++batch);
}

// One reconcile tick: apply-once on the cached matrix through the ledger. No cache means no write.
int ReconcileTick(const SyncContext& sync, VR::Ledger& ledger, std::int64_t now_ms,
                  const std::string& operation_suffix) {
    std::string cached_text;
    VisibilityMatrix::Result cached{};
    if (ReadText(sync.options.cache_path, cached_text))
        cached = VisibilityMatrix::Parse(cached_text);
    if (!cached.ok || !sync.map) {
        Report(sync.options.output_dir, "TILE_FILTER watch tick apply=skipped reason=no_cache");
        return 1;
    }
    ApplyOptions options = sync.options;
    const std::int64_t now_unix = sync.now_unix ? sync.now_unix() : 0;
    options.operation =
        "apply-" + std::to_string(static_cast<long long>(now_unix)) + "-" + operation_suffix;
    ledger.SetNow(now_ms);
    const int exit_code =
        RunApplyOnceCsv(options, cached_text, sync.map(cached.matrix), sync.users, &ledger);
    Report(sync.options.output_dir,
           "TILE_FILTER watch tick apply=cached apply_exit=" + std::to_string(exit_code) +
               " conflicts=" + std::to_string(ledger.Conflicts().size()));
    return exit_code;
}

} // namespace

WatchResult RunWatch(const WatchContext& context) {
    WatchResult result;
    const std::string& output_dir = context.sync.options.output_dir;
    VR::Ledger ledger;
    SyncState state;
    std::uint64_t batch = 0;
    std::int64_t now = context.now_ms ? context.now_ms() : 0;
    std::int64_t next_sync_ms = now;
    std::int64_t next_tick_ms = VR::NextTickMs(now);
    Report(output_dir, std::string("TILE_FILTER watch start reconcile=") +
                           (context.reconcile ? "on" : "off"));
    for (;;) {
        if (SentinelPresent(output_dir)) {
            result.stopped_by_sentinel = true;
            result.conflicts = ledger.Conflicts().size();
            Report(output_dir, "TILE_FILTER watch result=stopped_by_sentinel syncs=" +
                                   std::to_string(result.syncs) + " ticks=" + std::to_string(result.ticks) +
                                   " conflicts=" + std::to_string(result.conflicts));
            return result;
        }
        now = context.now_ms ? context.now_ms() : 0;
        if (now >= next_sync_ms) {
            SyncContext sync = context.sync;
            sync.jitter_permille =
                VP::JitterPermille(context.jitter_seed + static_cast<std::uint64_t>(result.syncs));
            sync.gate = context.reconcile ? &ledger : nullptr;
            sync.operation_suffix = NextOperationSuffix(batch);
            ledger.SetNow(now);
            const SyncResult step = RunSyncOnce(sync, state);
            ++result.syncs;
            next_sync_ms = now + step.next_delay_ms;
            // An apply of the sync step counts as the tick, so one period has at most one tick.
            if (step.apply != SyncApply::skipped)
                next_tick_ms = VR::NextTickMs(now);
            if (step.apply != SyncApply::skipped && step.apply_exit == 0 && context.on_good_apply)
                context.on_good_apply();
        }
        if (context.reconcile && now >= next_tick_ms) {
            if (ReconcileTick(context.sync, ledger, now, NextOperationSuffix(batch)) == 0 &&
                context.on_good_apply)
                context.on_good_apply();
            ++result.ticks;
            next_tick_ms = VR::NextTickMs(now);
        }
        std::int64_t wake_ms = next_sync_ms;
        if (context.reconcile)
            wake_ms = std::min(wake_ms, next_tick_ms);
        const std::int64_t delay_ms = std::clamp<std::int64_t>(wake_ms - now, 0, kWatchSentinelPollMs);
        if (context.sleep_ms && delay_ms > 0)
            context.sleep_ms(delay_ms);
    }
}

} // namespace Eden::TileFilter
