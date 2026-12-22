// SPDX-License-Identifier: GPL-3.0-or-later
#include "sync_once.h"
#include "tile_files.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace Eden::TileFilter {
namespace {

namespace VP = Eden::VisibilityPoll;

const char* FilterName(VP::Filter filter) {
    switch (filter) {
    case VP::Filter::Matrix: return "matrix";
    case VP::Filter::KeepCachedMatrix: return "cached";
    case VP::Filter::NoFiltering: return "none";
    }
    return "unknown";
}

// The poll rules see the fetch through the same fields as an HTTP answer.
VP::Response ResponseOf(const FetchOutcome& outcome) {
    VP::Response response;
    response.transfer_ok =
        outcome.ok || outcome.not_modified || outcome.failure == Failure::Throttled;
    response.status = outcome.not_modified ? 304 : outcome.status;
    response.document_valid = outcome.ok;
    response.retry_after = outcome.retry_after;
    response.etag = outcome.etag;
    response.last_modified = outcome.last_modified;
    return response;
}

} // namespace

const char* SyncKindName(VP::Kind kind) {
    switch (kind) {
    case VP::Kind::Fresh: return "fresh";
    case VP::Kind::NotModified: return "not_modified";
    case VP::Kind::Throttled: return "throttled";
    case VP::Kind::Failed: return "failed";
    }
    return "unknown";
}

const char* SyncApplyName(SyncApply apply) {
    switch (apply) {
    case SyncApply::skipped: return "skipped";
    case SyncApply::fetched: return "fetched";
    case SyncApply::cached: return "cached";
    }
    return "unknown";
}

SyncResult RunSyncOnce(const SyncContext& context, SyncState& state) {
    SyncResult result;
    std::string cached_text;
    VisibilityMatrix::Result cached{};
    if (!context.options.cache_path.empty() && ReadText(context.options.cache_path, cached_text))
        cached = VisibilityMatrix::Parse(cached_text);
    const bool has_cache = cached.ok;

    // A validator without a valid cache would turn a 304 into a failure, so none is sent.
    const VP::Validators validators = has_cache ? state.validators : VP::Validators{};
    ++state.attempt;
    const FetchOutcome outcome = context.fetch
                                     ? context.fetch(validators, state.had_failure, state.attempt)
                                     : FetchOutcome{};
    const std::int64_t now = context.now_unix ? context.now_unix() : 0;

    result.kind = VP::Classify(ResponseOf(outcome), has_cache);
    result.filter = VP::FilterAfter(result.kind, has_cache);

    ApplyOptions options = context.options;
    options.operation = "apply-" + std::to_string(static_cast<long long>(now));
    if (!context.operation_suffix.empty())
        options.operation += "-" + context.operation_suffix;
    if (result.kind == VP::Kind::Fresh) {
        result.apply = SyncApply::fetched;
        result.apply_exit = context.map
                                ? RunApplyOnceCsv(options, outcome.body, context.map(outcome.matrix),
                                                  context.users, context.gate)
                                : 1;
        // The validators belong to the cached document only. A refused document keeps none.
        std::string now_cached;
        if (ReadText(options.cache_path, now_cached) && now_cached == outcome.body)
            state.validators = VP::Validators{outcome.etag, outcome.last_modified};
        else
            state.validators = VP::Validators{};
        result.exit_code = result.apply_exit;
    } else if (result.kind == VP::Kind::Failed && has_cache) {
        result.apply = SyncApply::cached;
        result.apply_exit = context.map
                                ? RunApplyOnceCsv(options, cached_text, context.map(cached.matrix),
                                                  context.users, context.gate)
                                : 1;
        result.exit_code = result.apply_exit;
    } else if (result.kind == VP::Kind::Failed) {
        result.exit_code = 1;
    }

    switch (result.kind) {
    case VP::Kind::Fresh:
    case VP::Kind::NotModified:
        state.consecutive_failures = 0;
        state.had_failure = false;
        result.next_delay_ms = VP::PollDelayMs(context.jitter_permille);
        break;
    case VP::Kind::Throttled: {
        state.had_failure = true;
        const std::int64_t retry_after_ms = VP::RetryAfterMs(outcome.retry_after, now);
        // Retry-After: 0 or a past date must not start the next fetch at once, so a throttled answer
        // waits at least one poll period.
        result.next_delay_ms = std::max(retry_after_ms, VP::PollDelayMs(context.jitter_permille));
        break;
    }
    case VP::Kind::Failed:
        state.had_failure = true;
        ++state.consecutive_failures;
        result.next_delay_ms = VP::BackoffMs(state.consecutive_failures);
        break;
    }

    std::printf("TILE_FILTER sync kind=%s filter=%s failure=%s status=%d apply=%s apply_exit=%d "
                "failures=%d next_delay_ms=%lld\n",
                SyncKindName(result.kind), FilterName(result.filter), FailureName(outcome.failure),
                outcome.not_modified ? 304 : outcome.status, SyncApplyName(result.apply),
                result.apply_exit, state.consecutive_failures,
                static_cast<long long>(result.next_delay_ms));
    std::fflush(stdout);
    return result;
}

} // namespace Eden::TileFilter
