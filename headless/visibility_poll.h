// SPDX-License-Identifier: GPL-3.0-or-later
// Poll schedule, backoff and offline cache rules for the Google Sheet visibility matrix
// (spec #195, issue #212). Every function is pure over primitive inputs. The CSV parser and the
// whole-document validator stay in visibility_matrix.h (#206); the caller passes the verdict.
#pragma once
#include <algorithm>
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

namespace detail {

inline std::uint64_t SplitMix64(std::uint64_t state) {
    std::uint64_t z = state + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

inline std::string_view Trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

inline bool AllDigits(std::string_view text) {
    if (text.empty()) return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    return true;
}

inline bool ParseUnsigned(std::string_view text, unsigned& value) {
    if (!AllDigits(text)) return false;
    value = 0;
    for (char c : text) value = value * 10 + static_cast<unsigned>(c - '0');
    return true;
}

// Days since 1970-01-01 in the proleptic Gregorian calendar (Howard Hinnant's algorithm).
inline std::int64_t DaysFromCivil(std::int64_t year, unsigned month, unsigned day) {
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const auto yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

// IMF-fixdate only: "Sun, 06 Nov 1994 08:49:37 GMT".
inline bool ParseHttpDate(std::string_view text, std::int64_t& unix_seconds) {
    if (text.size() != 29 || text.substr(26) != "GMT" || text[3] != ',' || text[4] != ' ' ||
        text[7] != ' ' || text[11] != ' ' || text[16] != ' ' || text[19] != ':' ||
        text[22] != ':')
        return false;
    for (std::size_t i = 0; i < 3; ++i) {
        const char c = text[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
    }
    static const std::string_view kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    unsigned month = 0;
    for (unsigned i = 0; i < 12; ++i)
        if (text.substr(8, 3) == kMonths[i]) month = i + 1;
    unsigned day = 0;
    unsigned year = 0;
    unsigned hour = 0;
    unsigned minute = 0;
    unsigned second = 0;
    if (month == 0 || !ParseUnsigned(text.substr(5, 2), day) ||
        !ParseUnsigned(text.substr(12, 4), year) || !ParseUnsigned(text.substr(17, 2), hour) ||
        !ParseUnsigned(text.substr(20, 2), minute) || !ParseUnsigned(text.substr(23, 2), second))
        return false;
    if (day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59) return false;
    unix_seconds = DaysFromCivil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second;
    return true;
}

} // namespace detail

inline int JitterPermille(std::uint64_t seed) {
    constexpr std::uint64_t kSpan = 2 * kJitterPermille + 1;
    return static_cast<int>(detail::SplitMix64(seed) % kSpan) - kJitterPermille;
}

inline std::int64_t PollDelayMs(int jitter_permille) {
    const int jitter = std::clamp(jitter_permille, -kJitterPermille, kJitterPermille);
    return kPeriodMs + kPeriodMs * jitter / 1000;
}

inline std::int64_t BackoffMs(int consecutive_failures) {
    std::int64_t backoff = kBackoffBaseMs;
    for (int i = 1; i < consecutive_failures && backoff < kBackoffCapMs; ++i) backoff *= 2;
    return std::min(backoff, kBackoffCapMs);
}

// Retry-After in its delta-seconds or IMF-fixdate form. Returns -1 when the header is absent or
// invalid, and the caller falls back to the exponential backoff.
inline std::int64_t RetryAfterMs(std::string_view header, std::int64_t now_unix_s) {
    const std::string_view value = detail::Trim(header);
    if (value.empty()) return -1;
    if (detail::AllDigits(value)) {
        std::int64_t seconds = 0;
        for (char c : value) {
            seconds = seconds * 10 + (c - '0');
            if (seconds > kRetryAfterCapMs / 1000) return kRetryAfterCapMs;
        }
        return std::min(seconds * 1000, kRetryAfterCapMs);
    }
    std::int64_t date = 0;
    if (!detail::ParseHttpDate(value, date)) return -1;
    const std::int64_t ahead = date - now_unix_s;
    if (ahead <= 0) return 0;
    return std::min(ahead * 1000, kRetryAfterCapMs);
}

inline bool IsValidator(std::string_view value) {
    if (value.empty() || value.size() > kMaxValidatorBytes) return false;
    for (unsigned char c : value)
        if (c < 0x20 || c == 0x7f) return false;
    return true;
}

inline std::vector<Header> ConditionalHeaders(const Validators& validators) {
    std::vector<Header> headers;
    if (IsValidator(validators.etag)) headers.push_back({"If-None-Match", validators.etag});
    if (IsValidator(validators.last_modified))
        headers.push_back({"If-Modified-Since", validators.last_modified});
    return headers;
}

inline Kind Classify(const Response& response, bool has_valid_cache) {
    if (!response.transfer_ok) return Kind::Failed;
    if (response.status == 304) return has_valid_cache ? Kind::NotModified : Kind::Failed;
    if (response.status == 429 || response.status == 503) return Kind::Throttled;
    if (response.status == 200 && response.document_valid) return Kind::Fresh;
    return Kind::Failed;
}

inline Filter FilterAfter(Kind kind, bool has_valid_cache) {
    if (kind == Kind::Fresh) return Filter::Matrix;
    return has_valid_cache ? Filter::KeepCachedMatrix : Filter::NoFiltering;
}

inline bool MayStart(const Schedule& schedule, std::int64_t now_ms) {
    return !schedule.in_flight && now_ms >= schedule.next_due_ms;
}

inline Schedule Begin(Schedule schedule) {
    schedule.in_flight = true;
    return schedule;
}

inline Schedule Finish(Schedule schedule, Kind kind, std::int64_t retry_after_ms,
                       std::int64_t now_ms, int jitter_permille) {
    schedule.in_flight = false;
    if (kind == Kind::Fresh || kind == Kind::NotModified) {
        schedule.consecutive_failures = 0;
        schedule.next_due_ms = now_ms + PollDelayMs(jitter_permille);
        return schedule;
    }
    ++schedule.consecutive_failures;
    const bool honour_retry_after = kind == Kind::Throttled && retry_after_ms >= 0;
    schedule.next_due_ms =
        now_ms + (honour_retry_after ? retry_after_ms : BackoffMs(schedule.consecutive_failures));
    return schedule;
}

} // namespace Eden::VisibilityPoll
