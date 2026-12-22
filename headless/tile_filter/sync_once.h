// SPDX-License-Identifier: GPL-3.0-or-later
// One sync step of the tile filter (spec #195, issue #240): fetch the sheet export, classify the
// answer with the poll rules, and run apply-once through the console adapter on the fetched or the
// cached matrix. The watch mode (issue #241) calls RunSyncOnce on its timer with the same state.
#pragma once
#include "apply_once.h"
#include "sheet_fetch.h"
#include "../visibility_matrix.h"
#include "../visibility_plan.h"
#include "../visibility_poll.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Eden::TileFilter {

// One fetch of the sheet export. validators is empty when no valid cache exists.
using SyncFetchFn = std::function<FetchOutcome(const VisibilityPoll::Validators& validators,
                                               bool had_failure, int attempt)>;
// Maps the games of a matrix to the console tiles.
using SyncMapFn = std::function<VisibilityPlan::Mapping(const VisibilityMatrix::Matrix& matrix)>;
// The wall clock in Unix seconds.
using SyncClockFn = std::function<std::int64_t()>;

struct SyncContext {
    // The database, the output directory and the cache path. matrix_path and operation are not read.
    ApplyOptions options;
    std::vector<std::string> users;
    SyncFetchFn fetch;
    SyncMapFn map;
    SyncClockFn now_unix;
    int jitter_permille = 0;
    // The watch mode (issue #241) passes the reconcile ledger. sync passes none.
    VisibilityApply::Gate* gate = nullptr;
    // The watch mode sets a new suffix for each batch, so the operation id becomes
    // apply-<epoch>-<suffix> and two batches in the same second keep two ids. sync leaves it empty.
    std::string operation_suffix;
};

// Kept between steps by the caller. A new state sends no validator and has no backoff.
struct SyncState {
    VisibilityPoll::Validators validators;
    int consecutive_failures = 0;
    bool had_failure = false;
    int attempt = 0;
};

enum class SyncApply { skipped, fetched, cached };

struct SyncResult {
    VisibilityPoll::Kind kind = VisibilityPoll::Kind::Failed;
    VisibilityPoll::Filter filter = VisibilityPoll::Filter::NoFiltering;
    SyncApply apply = SyncApply::skipped;
    int apply_exit = 0;
    std::int64_t next_delay_ms = 0;
    int exit_code = 0;
};

const char* SyncKindName(VisibilityPoll::Kind kind);
const char* SyncApplyName(SyncApply apply);

// Runs one step and prints one TILE_FILTER sync line. A fresh document is applied and, through the
// adapter, cached. A failed fetch applies the cached matrix, or does nothing when no cache exists. A
// not-modified or throttled answer writes nothing. Only a failed fetch advances the backoff.
SyncResult RunSyncOnce(const SyncContext& context, SyncState& state);

} // namespace Eden::TileFilter
