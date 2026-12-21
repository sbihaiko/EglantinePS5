// SPDX-License-Identifier: GPL-3.0-or-later
// Poll schedule, backoff and offline cache rules for the Google Sheet visibility matrix
// (spec #195, issue #212). Every function is pure over primitive inputs. The CSV parser and the
// whole-document validator stay in visibility_matrix.h (#206); the caller passes the verdict.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityPoll {

inline constexpr std::int64_t kPeriodMs = 60000;
inline constexpr int kJitterPermille = 100;
inline constexpr std::int64_t kBackoffBaseMs = 1000;
inline constexpr std::int64_t kBackoffCapMs = 300000;
inline constexpr std::int64_t kRetryAfterCapMs = 3600000;
inline constexpr std::size_t kMaxValidatorBytes = 256;

// Fresh: a 200 with a valid document. NotModified: a 304 with a valid cache. Throttled: a 429 or
// 503. Failed: every other outcome, including a TLS failure and a rejected document.
enum class Kind { Fresh, NotModified, Throttled, Failed };

enum class Filter { Matrix, KeepCachedMatrix, NoFiltering };

struct Response {
    bool transfer_ok = true;
    int status = 0;
    bool document_valid = false;
    std::string retry_after;
    std::string etag;
    std::string last_modified;
};

struct Validators {
    std::string etag;
    std::string last_modified;
};

struct Header {
    std::string name;
    std::string value;
};

struct Schedule {
    std::int64_t next_due_ms = 0;
    int consecutive_failures = 0;
    bool in_flight = false;
};

inline int JitterPermille(std::uint64_t seed) {
    (void)seed;
    return 0;
}

inline std::int64_t PollDelayMs(int jitter_permille) {
    (void)jitter_permille;
    return 0;
}

inline std::int64_t BackoffMs(int consecutive_failures) {
    (void)consecutive_failures;
    return 0;
}

inline std::int64_t RetryAfterMs(std::string_view header, std::int64_t now_unix_s) {
    (void)header;
    (void)now_unix_s;
    return -1;
}

inline bool IsValidator(std::string_view value) {
    (void)value;
    return false;
}

inline std::vector<Header> ConditionalHeaders(const Validators& validators) {
    (void)validators;
    return {};
}

inline Kind Classify(const Response& response, bool has_valid_cache) {
    (void)response;
    (void)has_valid_cache;
    return Kind::Failed;
}

inline Filter FilterAfter(Kind kind, bool has_valid_cache) {
    (void)kind;
    (void)has_valid_cache;
    return Filter::NoFiltering;
}

inline bool MayStart(const Schedule& schedule, std::int64_t now_ms) {
    (void)schedule;
    (void)now_ms;
    return false;
}

inline Schedule Begin(Schedule schedule) { return schedule; }

inline Schedule Finish(Schedule schedule, Kind kind, std::int64_t retry_after_ms,
                       std::int64_t now_ms, int jitter_permille) {
    (void)kind;
    (void)retry_after_ms;
    (void)now_ms;
    (void)jitter_permille;
    return schedule;
}

} // namespace Eden::VisibilityPoll
