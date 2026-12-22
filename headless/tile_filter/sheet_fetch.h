// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../visibility_matrix.h"
#include "../visibility_poll.h"
#include "sheet_log.h"
#include "sheet_policy.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace Eden::TileFilter {

enum class TransportCode {
    Ok = 0,
    CouldNotResolveHost,
    CouldNotConnect,
    Timeout,
    RecvError,
    SendError,
    TlsVerifyFailed,
    SslConnectError,
    SslCertProblem,
    SslCacertBadfile,
    Other,
};

inline const char* TransportCodeName(TransportCode code) {
    switch (code) {
    case TransportCode::Ok:
        return "ok";
    case TransportCode::CouldNotResolveHost:
        return "resolve";
    case TransportCode::CouldNotConnect:
        return "connect";
    case TransportCode::Timeout:
        return "timeout";
    case TransportCode::RecvError:
        return "recv";
    case TransportCode::SendError:
        return "send";
    case TransportCode::TlsVerifyFailed:
        return "tls_verify_failed";
    case TransportCode::SslConnectError:
        return "ssl_connect";
    case TransportCode::SslCertProblem:
        return "ssl_cert";
    case TransportCode::SslCacertBadfile:
        return "ssl_ca_file";
    case TransportCode::Other:
        return "other";
    }
    return "unknown";
}

struct TransportRequest {
    std::string url;
    int connect_timeout_ms = kConnectTimeoutMs;
    int total_timeout_ms = kTotalTimeoutMs;
    std::size_t max_response_bytes = kMaxResponseBytes;
    std::string user_agent = kUserAgent;
    std::string ca_source;
    // Conditional request headers (issue #240). Empty means the header is not sent.
    std::string if_none_match;
    std::string if_modified_since;
};

struct TransportResponse {
    TransportCode code = TransportCode::Ok;
    int status = 0;
    int ssl_verify_result = 0;
    std::string location;
    std::string retry_after;
    std::string etag;
    std::string last_modified;
    std::string body;
    bool too_large = false;
    std::string detail;
    // Issue #249 transport diagnostics: the address curl opened a socket for ("ip:port"),
    // CURLINFO_OS_ERRNO and the curl error buffer text. Logged on a transport failure only.
    std::string peer;
    long os_errno = 0;
    std::string curl_error;
};

struct CaState {
    bool exists = false;
    bool readable = false;
};

using TransportFn = std::function<TransportResponse(const TransportRequest&)>;
using CaProbeFn = std::function<CaState()>;
using TimeFn = std::function<std::int64_t()>;
using LogSink = std::function<void(const std::string&)>;

struct Runtime {
    TransportFn transport;
    CaProbeFn ca_probe;
    TimeFn now_unix;
    TimeFn monotonic_ms;
    LogSink log;
};

struct FetchOutcome {
    bool ok = false;
    Failure failure = Failure::None;
    int status = 0;
    int attempt = 0;
    int retry_after_ms = 0;
    int redirects = 0;
    int ssl_verify_result = 0;
    bool recovered = false;
    std::string detail;
    VisibilityMatrix::Matrix matrix;
    // Issue #240: a 304 answer to a conditional request, the validated body, the raw Retry-After
    // header of a throttled answer, and the validators of a fresh answer.
    bool not_modified = false;
    std::string body;
    std::string retry_after;
    std::string etag;
    std::string last_modified;
};

class SheetClient {
  public:
    SheetClient(SheetConfig config, Runtime runtime)
        : config_(std::move(config)), runtime_(std::move(runtime)) {}

    const SheetConfig& config() const { return config_; }

    // validators, when set, makes the request conditional. Only a conditional request accepts a 304.
    FetchOutcome Fetch(bool had_prior_failure = false, int attempt = 1,
                       const VisibilityPoll::Validators* validators = nullptr) const {
        FetchOutcome outcome;
        outcome.attempt = attempt;

        if (!config_.fetch_enabled) {
            outcome.failure = Failure::Disabled;
            Emit("skipped", Failure::Disabled, 0, attempt, 0, "switch_off");
            return outcome;
        }
        if (!IsSha256Hex(config_.elf_sha256)) {
            outcome.failure = Failure::InvalidConfig;
            Emit("failed", Failure::InvalidConfig, 0, attempt, 0, "elf_sha256");
            return outcome;
        }
        if (config_.ca_source.empty()) {
            outcome.failure = Failure::InvalidConfig;
            Emit("failed", Failure::InvalidConfig, 0, attempt, 0, "ca_source");
            return outcome;
        }
        CaState ca;
        if (runtime_.ca_probe) {
            ca = runtime_.ca_probe();
        }
        if (!ca.exists || !ca.readable) {
            outcome.failure = Failure::CaMissing;
            Emit("failed", Failure::CaMissing, 0, attempt, 0,
                 ca.exists ? "ca_unreadable" : "ca_missing");
            return outcome;
        }
        const std::int64_t now = runtime_.now_unix ? runtime_.now_unix() : 0;
        if (!IsClockValid(now)) {
            outcome.failure = Failure::ClockInvalid;
            Emit("failed", Failure::ClockInvalid, 0, attempt, 0, "clock_out_of_range");
            return outcome;
        }
        if (!IsExportUrl(config_.export_url)) {
            outcome.failure = Failure::InvalidUrl;
            Emit("failed", Failure::InvalidUrl, 0, attempt, 0, "export_url");
            return outcome;
        }

        const std::int64_t start = runtime_.monotonic_ms ? runtime_.monotonic_ms() : 0;
        const std::int64_t deadline = start + kTotalTimeoutMs;
        std::string current_url = config_.export_url;
        int redirects = 0;
        std::size_t received_bytes = 0;
        const char* validation = "not_run";
        std::string if_none_match;
        std::string if_modified_since;
        if (validators != nullptr) {
            for (const VisibilityPoll::Header& header : VisibilityPoll::ConditionalHeaders(*validators)) {
                if (header.name == "If-None-Match") {
                    if_none_match = header.value;
                } else {
                    if_modified_since = header.value;
                }
            }
        }
        const bool conditional = !if_none_match.empty() || !if_modified_since.empty();

        auto fail = [&](Failure failure, int status, int retry_after_ms, std::string detail,
                        const TransportResponse* transport = nullptr) -> FetchOutcome {
            outcome.ok = false;
            outcome.failure = failure;
            outcome.status = status;
            outcome.retry_after_ms = retry_after_ms;
            outcome.redirects = redirects;
            outcome.detail = detail;
            Emit("failed", failure, status, attempt, retry_after_ms, detail, received_bytes,
                 validation, transport);
            return outcome;
        };

        while (true) {
            const std::int64_t before = runtime_.monotonic_ms ? runtime_.monotonic_ms() : 0;
            if (before >= deadline) {
                return fail(Failure::DeadlineExceeded, 0, 0, "deadline_before_request");
            }
            const std::int64_t remaining_ms = deadline - before;
            TransportRequest request;
            request.url = current_url;
            request.connect_timeout_ms =
                static_cast<int>(std::min<std::int64_t>(kConnectTimeoutMs, remaining_ms));
            request.total_timeout_ms =
                static_cast<int>(std::min<std::int64_t>(kTotalTimeoutMs, remaining_ms));
            request.max_response_bytes = kMaxResponseBytes;
            request.user_agent = kUserAgent;
            request.ca_source = config_.ca_source;
            request.if_none_match = if_none_match;
            request.if_modified_since = if_modified_since;
            TransportResponse response;
            if (runtime_.transport) {
                response = runtime_.transport(request);
            } else {
                response.code = TransportCode::Other;
                response.detail = "no_transport";
            }
            received_bytes = response.body.size();
            const std::int64_t after = runtime_.monotonic_ms ? runtime_.monotonic_ms() : 0;
            if (after >= deadline) {
                return fail(Failure::DeadlineExceeded, response.status, 0, "deadline_total");
            }
            outcome.ssl_verify_result = response.ssl_verify_result;
            if (response.too_large || response.body.size() > kMaxResponseBytes) {
                return fail(Failure::ResponseTooLarge, response.status, 0, "response_bytes");
            }
            if (response.code != TransportCode::Ok) {
                Failure failure = Failure::NetworkLost;
                std::string detail;
                switch (response.code) {
                case TransportCode::SslCacertBadfile:
                    failure = Failure::CaMissing;
                    detail = "ssl_ca_file";
                    break;
                case TransportCode::TlsVerifyFailed:
                case TransportCode::SslConnectError:
                case TransportCode::SslCertProblem:
                    if (IsClockVerifyCode(response.ssl_verify_result)) {
                        failure = Failure::ClockInvalid;
                        detail = "verify=" + std::to_string(response.ssl_verify_result);
                    } else if (IsCaOutdatedVerifyCode(response.ssl_verify_result)) {
                        failure = Failure::CaOutdated;
                        detail = "verify=" + std::to_string(response.ssl_verify_result);
                    } else {
                        failure = Failure::TlsFailure;
                        detail = "verify=" + std::to_string(response.ssl_verify_result) + "_" +
                                 TransportCodeName(response.code);
                    }
                    break;
                case TransportCode::Timeout:
                    failure = Failure::NetworkLost;
                    detail = "timeout";
                    break;
                case TransportCode::CouldNotResolveHost:
                    failure = Failure::NetworkLost;
                    detail = "resolve";
                    break;
                case TransportCode::CouldNotConnect:
                    failure = Failure::NetworkLost;
                    detail = "connect";
                    break;
                case TransportCode::RecvError:
                    failure = Failure::NetworkLost;
                    detail = "recv";
                    break;
                case TransportCode::SendError:
                    failure = Failure::NetworkLost;
                    detail = "send";
                    break;
                case TransportCode::Other:
                    failure = Failure::NetworkLost;
                    detail = response.detail.empty() ? "other" : response.detail;
                    break;
                case TransportCode::Ok:
                    failure = Failure::NetworkLost;
                    detail = "unknown";
                    break;
                }
                return fail(failure, response.status, 0, detail, &response);
            }

            const int status = response.status;
            if (status == 301 || status == 302 || status == 303 || status == 307 ||
                status == 308) {
                if (redirects >= kMaxRedirects) {
                    return fail(Failure::RedirectLimit, status, 0, "max_redirects");
                }
                std::string next_url;
                if (!ResolveRedirect(current_url, response.location, next_url)) {
                    return fail(Failure::RedirectRejected, status, 0, "location");
                }
                ++redirects;
                current_url = std::move(next_url);
                continue;
            }
            if (status == 304 && conditional) {
                outcome.ok = false;
                outcome.not_modified = true;
                outcome.failure = Failure::None;
                outcome.status = status;
                outcome.redirects = redirects;
                outcome.detail = "not_modified";
                Emit("not_modified", Failure::None, status, attempt, 0, outcome.detail,
                     received_bytes, validation);
                return outcome;
            }
            if (status == 403 || status == 404) {
                return fail(Failure::SharingRevoked, status, 0, "status");
            }
            if (status == 429 || status == 503) {
                const int retry_after_ms = ParseRetryAfterMs(response.retry_after);
                outcome.retry_after = response.retry_after;
                return fail(Failure::Throttled, status, retry_after_ms, "retry_after");
            }
            if (status != 200) {
                return fail(Failure::HttpStatus, status, 0, "unexpected_status");
            }

            VisibilityMatrix::Result parsed = VisibilityMatrix::Parse(response.body);
            if (!parsed.ok) {
                validation = VisibilityMatrix::ErrorName(parsed.error);
                return fail(Failure::CsvInvalid, status, 0, validation);
            }
            outcome.ok = true;
            outcome.failure = Failure::None;
            outcome.status = status;
            outcome.retry_after_ms = 0;
            outcome.redirects = redirects;
            outcome.recovered = had_prior_failure;
            outcome.detail = had_prior_failure ? "after_failure" : "ok";
            outcome.matrix = std::move(parsed.matrix);
            outcome.body = std::move(response.body);
            outcome.etag = std::move(response.etag);
            outcome.last_modified = std::move(response.last_modified);
            Emit(had_prior_failure ? "recovered" : "fetched", Failure::None, status, attempt, 0,
                 outcome.detail, received_bytes, "ok");
            return outcome;
        }
    }

    void LogBusy(int attempt) const {
        Emit("busy", Failure::Busy, 0, attempt, 0, "request_in_progress");
    }

  private:
    void Emit(const char* event, Failure failure, int status, int attempt, int retry_after_ms,
              const std::string& detail, std::size_t bytes = 0,
              const char* validation = "not_run",
              const TransportResponse* transport = nullptr) const {
        if (!runtime_.log) {
            return;
        }
        LogRecord record;
        record.timestamp = runtime_.now_unix ? runtime_.now_unix() : 0;
        record.elf_sha256 = config_.elf_sha256;
        record.ca_source = config_.ca_source;
        record.event = event;
        record.error = FailureName(failure);
        record.status = status;
        record.attempt = attempt;
        record.retry_after_ms = retry_after_ms;
        record.detail = detail;
        record.bytes = bytes;
        record.validation = validation;
        if (transport != nullptr) {
            // Issue #249: a transport failure appends its diagnostics after validation.
            record.transport_failed = true;
            record.peer = transport->peer;
            record.os_errno = transport->os_errno;
            record.curl_error = transport->curl_error;
        }
        runtime_.log(FormatLogLine(record));
    }

    SheetConfig config_;
    Runtime runtime_;
};

struct PollResult {
    FetchOutcome fetch;
    int next_delay_ms = kPollIntervalMs;
    bool busy = false;
};

class SheetPoller {
  public:
    SheetPoller(SheetConfig config, Runtime runtime)
        : client_(std::move(config), std::move(runtime)) {}

    PollResult Poll(int jitter_permille = 0) {
        PollResult result;
        if (busy_) {
            result.busy = true;
            result.fetch.failure = Failure::Busy;
            result.fetch.attempt = attempt_;
            result.next_delay_ms = 0;
            client_.LogBusy(attempt_);
            return result;
        }
        busy_ = true;
        ++attempt_;
        result.fetch = client_.Fetch(had_failure_, attempt_);
        busy_ = false;
        const FetchOutcome& outcome = result.fetch;
        if (outcome.ok) {
            last_matrix_ = outcome.matrix;
            has_matrix_ = true;
            had_failure_ = false;
            last_failure_ = Failure::None;
            consecutive_throttles_ = 0;
            result.next_delay_ms = PollDelayMs(jitter_permille);
        } else if (outcome.failure == Failure::Disabled) {
            result.next_delay_ms = PollDelayMs(jitter_permille);
        } else {
            had_failure_ = true;
            last_failure_ = outcome.failure;
            if (outcome.failure == Failure::Throttled) {
                ++consecutive_throttles_;
                if (consecutive_throttles_ >= kMaxThrottleRetries) {
                    consecutive_throttles_ = 0;
                    result.next_delay_ms = PollDelayMs(jitter_permille);
                } else {
                    result.next_delay_ms =
                        ThrottleDelayMs(consecutive_throttles_, outcome.retry_after_ms);
                }
            } else {
                consecutive_throttles_ = 0;
                result.next_delay_ms = PollDelayMs(jitter_permille);
            }
        }
        return result;
    }

    bool HasMatrix() const { return has_matrix_; }
    const VisibilityMatrix::Matrix& LastMatrix() const { return last_matrix_; }
    bool HadFailure() const { return had_failure_; }
    Failure LastFailure() const { return last_failure_; }
    int Attempts() const { return attempt_; }

  private:
    SheetClient client_;
    bool busy_ = false;
    bool had_failure_ = false;
    bool has_matrix_ = false;
    int attempt_ = 0;
    int consecutive_throttles_ = 0;
    Failure last_failure_ = Failure::None;
    VisibilityMatrix::Matrix last_matrix_;
};

} // namespace Eden::TileFilter
