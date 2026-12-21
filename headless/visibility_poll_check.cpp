// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the visibility matrix poll schedule, backoff, conditional request and offline
// cache rules (visibility_poll.h, spec #195, issue #212). No console is needed: the documents
// are CSV text checked by the #206 parser.
#include "visibility_matrix.h"
#include "visibility_poll.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace Eden::VisibilityPoll;

namespace {

int g_failures = 0;
int g_checks = 0;

void Require(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

// Sun, 06 Nov 1994 08:49:37 GMT is Unix time 784111777 (the RFC 7231 example).
constexpr std::int64_t kDate1994 = 784111777;
const char* const kDate1994Header = "Sun, 06 Nov 1994 08:49:37 GMT";

const std::string kValidDoc =
    "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n"
    "1,1,genesis-sonic,genesis,1,0\n"
    "1,1,atari-centipede,atari2600,0,1\n";

bool DocumentValid(const std::string& body) { return Eden::VisibilityMatrix::Parse(body).ok; }

Response Reply(int status, bool document_valid = false) {
    Response response;
    response.status = status;
    response.document_valid = document_valid;
    return response;
}

void CheckJitter() {
    Require(PollDelayMs(0) == 60000, "poll delay with no jitter is 60 s");
    Require(PollDelayMs(100) == 66000, "poll delay with +10 percent jitter is 66 s");
    Require(PollDelayMs(-100) == 54000, "poll delay with -10 percent jitter is 54 s");
    Require(PollDelayMs(250) == 66000, "poll jitter is clamped to +10 percent");
    Require(PollDelayMs(-250) == 54000, "poll jitter is clamped to -10 percent");

    std::set<int> distinct;
    bool jitter_in_range = true;
    bool delay_in_range = true;
    for (std::uint64_t seed = 0; seed < 1000; ++seed) {
        const int jitter = JitterPermille(seed);
        distinct.insert(jitter);
        if (jitter < -100 || jitter > 100) jitter_in_range = false;
        const std::int64_t delay = PollDelayMs(jitter);
        if (delay < 54000 || delay > 66000) delay_in_range = false;
    }
    Require(jitter_in_range, "seeded jitter stays within +/-10 percent for every seed");
    Require(delay_in_range, "poll delay stays within 54 s to 66 s for every seed");
    Require(distinct.size() > 10, "seeded jitter varies across seeds");
    Require(JitterPermille(42) == JitterPermille(42), "seeded jitter is deterministic");
}

void CheckMayStartAndOneInFlight() {
    Schedule schedule;
    schedule.next_due_ms = 1000;
    Require(!MayStart(schedule, 999), "no request starts before the due time");
    Require(MayStart(schedule, 1000), "a request starts at the due time when idle");

    const Schedule started = Begin(schedule);
    Require(!MayStart(started, 5000), "no second request starts while one is in flight");

    const Schedule finished = Finish(started, Kind::Fresh, -1, 5000, 0);
    Require(!finished.in_flight, "a finished request clears the in-flight flag");
    Require(!MayStart(finished, 64999), "the next poll waits one period after a fresh result");
    Require(MayStart(finished, 65000), "the next poll starts one period after a fresh result");
}

void CheckFreshSchedule() {
    const Schedule fresh = Finish(Begin(Schedule{}), Kind::Fresh, -1, 10000, 0);
    Require(fresh.next_due_ms == 70000, "a fresh result schedules the next poll at 60 s");
    Require(fresh.consecutive_failures == 0, "a fresh result leaves no failure count");

    const Schedule jittered = Finish(Begin(Schedule{}), Kind::Fresh, -1, 10000, 100);
    Require(jittered.next_due_ms == 76000, "jitter moves the next poll to 66 s");

    const Schedule not_modified = Finish(Begin(Schedule{}), Kind::NotModified, -1, 10000, 0);
    Require(not_modified.next_due_ms == 70000, "a 304 schedules the next poll at 60 s");
}

void CheckBackoffTable() {
    Require(BackoffMs(1) == 1000, "first backoff is 1 s");
    Require(BackoffMs(2) == 2000, "second backoff doubles to 2 s");
    Require(BackoffMs(3) == 4000, "third backoff doubles to 4 s");
    Require(BackoffMs(9) == 256000, "ninth backoff is 256 s");
    Require(BackoffMs(10) == 300000, "backoff is capped at 300 s");
    Require(BackoffMs(20) == 300000, "backoff stays at the 300 s cap");
}

void CheckRetryAfterSeconds() {
    Require(RetryAfterMs("120", kDate1994) == 120000, "Retry-After seconds become milliseconds");
    Require(RetryAfterMs("0", kDate1994) == 0, "Retry-After zero seconds is zero");
    Require(RetryAfterMs("  7  ", kDate1994) == 7000, "Retry-After seconds ignore surrounding spaces");
    Require(RetryAfterMs("3600", kDate1994) == 3600000, "Retry-After at the cap is honoured");
    Require(RetryAfterMs("99999", kDate1994) == 3600000, "Retry-After above the cap is capped");
    Require(RetryAfterMs("99999999999999999999", kDate1994) == 3600000,
            "a huge Retry-After does not overflow");
}

void CheckRetryAfterHttpDate() {
    Require(RetryAfterMs(kDate1994Header, kDate1994 - 90) == 90000,
            "a Retry-After HTTP-date 90 s ahead becomes 90000 ms");
    Require(RetryAfterMs(kDate1994Header, kDate1994) == 0,
            "a Retry-After HTTP-date equal to now is zero");
    Require(RetryAfterMs(kDate1994Header, kDate1994 + 10) == 0,
            "a Retry-After HTTP-date in the past is zero");
    Require(RetryAfterMs("Sun, 06 Nov 2094 08:49:37 GMT", kDate1994) == 3600000,
            "a far-future Retry-After HTTP-date is capped");
}

void CheckRetryAfterInvalid() {
    const std::vector<std::string> invalid = {
        "", "   ", "soon", "-5", "1.5", "1e3",
        "Sun, 06 Nov 1994 08:49:37 PST",
        "Sun, 06 Nov 1994 08:49 GMT",
        "Sun, 32 Nov 1994 08:49:37 GMT",
        "Sun, 06 Xyz 1994 08:49:37 GMT",
    };
    for (const std::string& header : invalid) {
        const std::string what = "Retry-After \"" + header + "\" is invalid and yields -1";
        Require(RetryAfterMs(header, kDate1994) == -1, what.c_str());
    }
}

void CheckThrottleHonoursRetryAfter() {
    const Schedule seconds =
        Finish(Begin(Schedule{}), Kind::Throttled, RetryAfterMs("120", kDate1994), 1000, 0);
    Require(seconds.next_due_ms == 121000, "a 429 with Retry-After 120 waits 120 s");
    Require(seconds.consecutive_failures == 1, "a 429 counts as one failure");
    Require(!seconds.in_flight, "a finished 429 clears the in-flight flag");

    const std::int64_t date_ms = RetryAfterMs(kDate1994Header, kDate1994 - 90);
    const Schedule date = Finish(Begin(Schedule{}), Kind::Throttled, date_ms, 5000, 0);
    Require(date.next_due_ms == 95000, "a 503 with a 90 s HTTP-date waits 90 s");

    Schedule bare = Begin(Schedule{});
    bare = Finish(bare, Kind::Throttled, -1, 1000, 0);
    Require(bare.next_due_ms == 2000, "a 429 without Retry-After waits the first backoff");
    bare = Finish(Begin(bare), Kind::Throttled, -1, 1000, 0);
    Require(bare.next_due_ms == 3000, "a 429 without Retry-After doubles its backoff");

    Schedule failed = Begin(Schedule{});
    for (int i = 0; i < 3; ++i) failed = Finish(Begin(failed), Kind::Failed, -1, 0, 0);
    const Schedule honoured = Finish(Begin(failed), Kind::Throttled, 1000, 0, 0);
    Require(honoured.next_due_ms == 1000,
            "Retry-After wins over a larger exponential backoff");
}

void CheckFailureBackoff() {
    Schedule schedule;
    const std::int64_t expected[] = {1000, 2000, 4000, 8000, 16000};
    for (int i = 0; i < 5; ++i) {
        schedule = Finish(Begin(schedule), Kind::Failed, -1, 0, 0);
        Require(schedule.next_due_ms == expected[i], "a failed fetch doubles the backoff");
    }
    for (int i = 0; i < 20; ++i) schedule = Finish(Begin(schedule), Kind::Failed, -1, 0, 0);
    Require(schedule.next_due_ms == 300000, "a failed fetch backoff stops at the 300 s cap");
}

void CheckSuccessResetsBackoff() {
    Schedule schedule;
    for (int i = 0; i < 4; ++i) schedule = Finish(Begin(schedule), Kind::Failed, -1, 0, 0);

    const Schedule fresh = Finish(Begin(schedule), Kind::Fresh, -1, 0, 0);
    Require(fresh.consecutive_failures == 0, "a fresh result resets the failure count");
    const Schedule after_fresh = Finish(Begin(fresh), Kind::Failed, -1, 0, 0);
    Require(after_fresh.next_due_ms == 1000, "the first failure after a fresh result waits 1 s");

    Schedule two;
    for (int i = 0; i < 2; ++i) two = Finish(Begin(two), Kind::Failed, -1, 0, 0);
    const Schedule not_modified = Finish(Begin(two), Kind::NotModified, -1, 0, 0);
    Require(not_modified.consecutive_failures == 0, "a 304 resets the failure count");
}

void CheckValidators() {
    Require(IsValidator("\"abc\""), "a quoted ETag is a valid validator");
    Require(IsValidator("Sun, 06 Nov 1994 08:49:37 GMT"), "an HTTP-date is a valid validator");
    Require(!IsValidator(""), "an empty validator is not supplied");
    Require(!IsValidator("a\r\nX-Injected: 1"), "a validator with CR or LF is rejected");
    Require(!IsValidator(std::string("a\x01", 2)), "a validator with a control byte is rejected");
    Require(IsValidator(std::string(256, 'a')), "a 256-byte validator is accepted");
    Require(!IsValidator(std::string(257, 'a')), "a 257-byte validator is rejected");
}

void CheckConditionalHeaders() {
    Require(ConditionalHeaders(Validators{}).empty(),
            "no conditional header is sent when the server supplied no validator");

    const std::vector<Header> etag = ConditionalHeaders(Validators{"\"abc\"", ""});
    Require(etag.size() == 1 && etag[0].name == "If-None-Match" && etag[0].value == "\"abc\"",
            "an ETag sends If-None-Match only");

    const std::vector<Header> modified = ConditionalHeaders(Validators{"", kDate1994Header});
    Require(modified.size() == 1 && modified[0].name == "If-Modified-Since" &&
                modified[0].value == kDate1994Header,
            "a Last-Modified sends If-Modified-Since only");

    const std::vector<Header> both = ConditionalHeaders(Validators{"\"abc\"", kDate1994Header});
    Require(both.size() == 2, "both validators send both conditional headers");

    const std::vector<Header> injected =
        ConditionalHeaders(Validators{"\"abc\"\r\nX-Injected: 1", ""});
    Require(injected.empty(), "an ETag with CR or LF is not echoed back");
}

void CheckClassify() {
    Require(Classify(Reply(200, true), false) == Kind::Fresh,
            "a 200 with a valid document is fresh");
    Require(Classify(Reply(304), false) == Kind::Failed,
            "a 304 without a valid cache is a failure");
    Require(Classify(Reply(304), true) == Kind::NotModified,
            "a 304 with a valid cache is not modified");
    Require(Classify(Reply(429), false) == Kind::Throttled, "a 429 is throttled");
    Require(Classify(Reply(503), true) == Kind::Throttled, "a 503 is throttled");
    Require(Classify(Reply(200, false), true) == Kind::Failed,
            "a 200 whose document is rejected is a failure");
    Require(Classify(Reply(500), true) == Kind::Failed, "a 500 is a failure");

    Response tls;
    tls.transfer_ok = false;
    Require(Classify(tls, true) == Kind::Failed, "a TLS failure is a failure");
}

void CheckFilterDecision() {
    const bool states[] = {false, true};
    for (bool cache : states) {
        Require(FilterAfter(Kind::Fresh, cache) == Filter::Matrix,
                "a fresh result activates the validated matrix");
    }
    Require(FilterAfter(Kind::NotModified, true) == Filter::KeepCachedMatrix,
            "a 304 keeps the cached matrix");
    Require(FilterAfter(Kind::Throttled, true) == Filter::KeepCachedMatrix,
            "a throttled fetch keeps the last validated matrix");
    Require(FilterAfter(Kind::Throttled, false) == Filter::NoFiltering,
            "a throttled fetch with no valid cache performs no filtering");
    Require(FilterAfter(Kind::Failed, true) == Filter::KeepCachedMatrix,
            "a fetch failure keeps the last validated matrix");
    Require(FilterAfter(Kind::Failed, false) == Filter::NoFiltering,
            "a fetch failure with no valid cache performs no filtering");

    const Kind failures[] = {Kind::Throttled, Kind::Failed, Kind::NotModified};
    for (Kind kind : failures) {
        for (bool cache : states) {
            Require(FilterAfter(kind, cache) != Filter::Matrix,
                    "a failed or unchanged fetch never activates a new matrix");
        }
    }
}

void CheckOfflineCacheFailureCases() {
    const std::string html = "<!DOCTYPE html><html><body>Sign in to continue</body></html>";
    Require(!DocumentValid(html), "fixture: an HTML login page is not a valid document");
    const Response revoked = Reply(200, DocumentValid(html));
    Require(Classify(revoked, true) == Kind::Failed, "revoked sharing is a failure");
    Require(FilterAfter(Classify(revoked, true), true) == Filter::KeepCachedMatrix,
            "revoked sharing keeps the cached matrix");
    Require(FilterAfter(Classify(revoked, false), false) == Filter::NoFiltering,
            "revoked sharing with no cache performs no filtering");

    const Response wrong_gid = Reply(404);
    Require(Classify(wrong_gid, true) == Kind::Failed, "a wrong GID is a failure");
    Require(FilterAfter(Classify(wrong_gid, false), false) == Filter::NoFiltering,
            "a wrong GID with no cache performs no filtering");

    Response tls;
    tls.transfer_ok = false;
    tls.status = 0;
    Require(FilterAfter(Classify(tls, true), true) == Filter::KeepCachedMatrix,
            "a TLS failure keeps the cached matrix");
    Require(FilterAfter(Classify(tls, false), false) == Filter::NoFiltering,
            "a TLS failure with no cache performs no filtering");

    const std::string malformed =
        "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n"
        "1,1,genesis-sonic,genesis,2,0\n";
    Require(!DocumentValid(malformed), "fixture: a cell other than 1 or 0 is rejected");
    const Response bad_csv = Reply(200, DocumentValid(malformed));
    Require(Classify(bad_csv, true) == Kind::Failed, "a malformed CSV is a failure");
    Require(FilterAfter(Classify(bad_csv, true), true) == Filter::KeepCachedMatrix,
            "a malformed CSV keeps the cached matrix");

    const std::string header_only =
        "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n";
    Require(!DocumentValid(header_only), "fixture: a header with no game rows is rejected");
    const Response empty_doc = Reply(200, DocumentValid(header_only));
    Require(FilterAfter(Classify(empty_doc, false), false) == Filter::NoFiltering,
            "an empty document never yields an allowlist");
}

void CheckValidFetchReplacesCache() {
    Require(DocumentValid(kValidDoc), "fixture: the valid export is accepted");
    const Response fresh = Reply(200, DocumentValid(kValidDoc));
    Require(Classify(fresh, false) == Kind::Fresh, "a valid export is fresh");
    Require(FilterAfter(Classify(fresh, true), true) == Filter::Matrix,
            "a valid export replaces the cached matrix");
}

} // namespace

int main() {
    CheckJitter();
    CheckMayStartAndOneInFlight();
    CheckFreshSchedule();
    CheckBackoffTable();
    CheckRetryAfterSeconds();
    CheckRetryAfterHttpDate();
    CheckRetryAfterInvalid();
    CheckThrottleHonoursRetryAfter();
    CheckFailureBackoff();
    CheckSuccessResetsBackoff();
    CheckValidators();
    CheckConditionalHeaders();
    CheckClassify();
    CheckFilterDecision();
    CheckOfflineCacheFailureCases();
    CheckValidFetchReplacesCache();
    if (g_failures != 0) {
        std::fprintf(stderr, "Visibility poll: %d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    std::puts("Visibility poll: schedule, backoff, conditional request and offline cache PASS");
    return 0;
}
