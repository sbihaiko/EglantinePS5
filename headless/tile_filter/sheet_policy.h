// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace Eden::TileFilter {

// Every new behavior of the tile filter fetch is off unless this switch is truthy.
inline constexpr const char* kFetchSwitch = "EDEN_TILE_FILTER_FETCH";

// Picks the sheet CSV endpoint (issue #249). Unset or empty is the export endpoint; "gviz" is
// the gviz endpoint on the same host, which answers without a redirect. Any other value is
// refused.
inline constexpr const char* kSheetEndpointSwitch = "EDEN_TILE_FILTER_SHEET_ENDPOINT";
inline constexpr const char* kSheetEndpointGviz = "gviz";

enum class SheetEndpoint { Export, Gviz };

inline constexpr const char* kLogPrefix = "TILE_FILTER_FETCH";
inline constexpr const char* kUserAgent = "EglantinePS5-TileFilter/1";

// Fixed limits. No field or switch can raise or turn these off.
inline constexpr int kConnectTimeoutMs = 5000;
inline constexpr int kTotalTimeoutMs = 15000;
inline constexpr std::size_t kMaxResponseBytes = 256u * 1024u;
inline constexpr int kMaxRedirects = 3;

inline constexpr std::size_t kMaxRows = 4096;
inline constexpr std::size_t kMaxColumns = 64;
inline constexpr std::size_t kMaxFieldBytes = 1024;
inline constexpr std::size_t kMaxGameKeyBytes = 64;
inline constexpr std::size_t kMaxSystemBytes = 64;
inline constexpr std::size_t kMaxRomLocatorBytes = 512;
inline constexpr std::size_t kMaxUserIdBytes = 64;
inline constexpr std::size_t kMaxSpreadsheetIdBytes = 128;

// The wall clock must be inside [2025-01-01T00:00:00Z, 2100-01-01T00:00:00Z).
inline constexpr std::int64_t kMinValidClockUnix = 1735689600;
inline constexpr std::int64_t kMaxValidClockUnix = 4102444800;

inline constexpr int kPollIntervalMs = 60000;
inline constexpr int kPollJitterMaxPermille = 100;
inline constexpr int kRetryAfterCapMs = 300000;
inline constexpr int kRetryBaseMs = 1000;
inline constexpr int kMaxThrottleRetries = 4;

// TLS verification is fixed. No field, switch, flag or fallback turns it off.
inline constexpr bool kTlsVerifyPeer = true;
inline constexpr bool kTlsVerifyHost = true;
inline constexpr long kTlsVerifyHostValue = 2L;

inline bool Truthy(const char* value) {
    return value != nullptr && value[0] != '\0' && std::string_view(value) != "0";
}

struct SheetConfig {
    bool fetch_enabled = false;
    std::string export_url; // the export or the gviz URL (SheetEndpoint)
    std::string elf_sha256;
    std::string ca_source;
};

// Reads the switch into the copied configuration once, at start.
inline SheetConfig ReadSheetConfig(const char* switch_value) {
    SheetConfig config;
    config.fetch_enabled = Truthy(switch_value);
    return config;
}

inline bool IsSha256Hex(std::string_view text) {
    if (text.size() != 64) {
        return false;
    }
    for (char c : text) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                         (c >= 'A' && c <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

inline bool IsClockValid(std::int64_t unix_seconds) {
    return unix_seconds >= kMinValidClockUnix && unix_seconds < kMaxValidClockUnix;
}

inline bool ValidSpreadsheetId(std::string_view id) {
    if (id.empty() || id.size() > kMaxSpreadsheetIdBytes) {
        return false;
    }
    for (char c : id) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool ValidGid(std::string_view gid) {
    if (gid.empty() || gid.size() > 15) {
        return false;
    }
    for (char c : gid) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

inline std::string BuildExportUrl(std::string_view spreadsheet_id, std::string_view gid) {
    if (!ValidSpreadsheetId(spreadsheet_id) || !ValidGid(gid)) {
        return {};
    }
    return "https://docs.google.com/spreadsheets/d/" + std::string(spreadsheet_id) +
           "/export?format=csv&gid=" + std::string(gid);
}

// https://docs.google.com/spreadsheets/d/<id>/gviz/tq?tqx=out:csv&gid=<gid> (issue #249).
inline std::string BuildGvizUrl(std::string_view spreadsheet_id, std::string_view gid) {
    if (!ValidSpreadsheetId(spreadsheet_id) || !ValidGid(gid)) {
        return {};
    }
    return "https://docs.google.com/spreadsheets/d/" + std::string(spreadsheet_id) +
           "/gviz/tq?tqx=out:csv&gid=" + std::string(gid);
}

// Reads the endpoint switch value. Returns false, and leaves out alone, for a refused value.
inline bool ParseSheetEndpoint(const char* value, SheetEndpoint& out) {
    if (value == nullptr || value[0] == '\0') {
        out = SheetEndpoint::Export;
        return true;
    }
    if (std::string_view(value) == kSheetEndpointGviz) {
        out = SheetEndpoint::Gviz;
        return true;
    }
    return false;
}

inline std::string BuildSheetUrl(SheetEndpoint endpoint, std::string_view spreadsheet_id,
                                 std::string_view gid) {
    return endpoint == SheetEndpoint::Gviz ? BuildGvizUrl(spreadsheet_id, gid)
                                           : BuildExportUrl(spreadsheet_id, gid);
}

struct ParsedUrl {
    std::string scheme;
    std::string host;
    std::string port;
    std::string path;
    std::string query;
};

inline std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

inline bool UrlCharactersAllowed(std::string_view url) {
    if (url.empty() || url.size() > 2048) {
        return false;
    }
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f || c == '\\') {
            return false;
        }
    }
    return true;
}

inline bool ParseUrl(const std::string& url, ParsedUrl& out) {
    if (!UrlCharactersAllowed(url)) {
        return false;
    }
    if (url.find('#') != std::string::npos) {
        return false;
    }
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos || scheme_end == 0) {
        return false;
    }
    const std::string scheme = LowerAscii(std::string_view(url).substr(0, scheme_end));
    if (scheme.empty() || !std::isalpha(static_cast<unsigned char>(scheme[0]))) {
        return false;
    }
    for (char c : scheme) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '-' && c != '.') {
            return false;
        }
    }
    const std::size_t authority_start = scheme_end + 3;
    const std::size_t path_start = url.find('/', authority_start);
    const std::string authority =
        url.substr(authority_start, path_start == std::string::npos ? std::string::npos
                                                                   : path_start - authority_start);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        authority.find('[') != std::string::npos || authority.find(']') != std::string::npos) {
        return false;
    }
    const std::size_t colon = authority.find(':');
    if (colon != std::string::npos && authority.find(':', colon + 1) != std::string::npos) {
        return false;
    }
    std::string host = authority;
    std::string port;
    if (colon != std::string::npos) {
        host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
        if (port.empty()) {
            return false;
        }
        for (char c : port) {
            if (c < '0' || c > '9') {
                return false;
            }
        }
    }
    if (host.empty() || host.front() == '.' || host.back() == '.') {
        return false;
    }
    host = LowerAscii(host);
    std::size_t label_start = 0;
    while (label_start <= host.size()) {
        const std::size_t dot = host.find('.', label_start);
        const std::size_t label_end = dot == std::string::npos ? host.size() : dot;
        if (label_end == label_start || host[label_start] == '-' || host[label_end - 1] == '-') {
            return false;
        }
        for (std::size_t i = label_start; i < label_end; ++i) {
            const char c = host[i];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
                return false;
            }
        }
        if (dot == std::string::npos) {
            break;
        }
        label_start = dot + 1;
    }
    std::string path;
    std::string query;
    if (path_start != std::string::npos) {
        const std::size_t query_start = url.find('?', path_start);
        if (query_start == std::string::npos) {
            path = url.substr(path_start);
        } else {
            path = url.substr(path_start, query_start - path_start);
            query = url.substr(query_start + 1);
        }
    }
    if (path.empty()) {
        path = "/";
    }
    if (path.front() != '/') {
        return false;
    }
    out.scheme = scheme;
    out.host = host;
    out.port = port;
    out.path = path;
    out.query = query;
    return true;
}

inline bool HostHasSuffix(std::string_view host, std::string_view suffix) {
    if (host == suffix) {
        return true;
    }
    if (host.size() <= suffix.size() + 1) {
        return false;
    }
    const std::size_t offset = host.size() - suffix.size();
    return host[offset - 1] == '.' && host.substr(offset) == suffix;
}

inline bool IsGoogleHost(std::string_view host) {
    if (host.empty() || host.back() == '.') {
        return false;
    }
    const std::string lower = LowerAscii(host);
    for (char c : lower) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) {
            return false;
        }
    }
    return HostHasSuffix(lower, "google.com") || HostHasSuffix(lower, "googleusercontent.com");
}

inline bool HasQueryParam(const std::string& query, std::string_view key, std::string_view value) {
    std::size_t start = 0;
    while (start <= query.size()) {
        const std::size_t amp = query.find('&', start);
        const std::size_t end = amp == std::string::npos ? query.size() : amp;
        const std::string_view part(query.data() + start, end - start);
        const std::size_t eq = part.find('=');
        if (eq != std::string_view::npos) {
            if (part.substr(0, eq) == key && part.substr(eq + 1) == value) {
                return true;
            }
        }
        if (amp == std::string::npos) {
            break;
        }
        start = amp + 1;
    }
    return false;
}

inline bool HasQueryKeyValue(const std::string& query, std::string_view key, std::string& value) {
    std::size_t start = 0;
    while (start <= query.size()) {
        const std::size_t amp = query.find('&', start);
        const std::size_t end = amp == std::string::npos ? query.size() : amp;
        const std::string_view part(query.data() + start, end - start);
        const std::size_t eq = part.find('=');
        if (eq != std::string_view::npos && part.substr(0, eq) == key) {
            value = std::string(part.substr(eq + 1));
            return true;
        }
        if (amp == std::string::npos) {
            break;
        }
        start = amp + 1;
    }
    return false;
}

// Accepts https://docs.google.com/spreadsheets/d/<id><tail>?<query> when the query carries
// key=value and a valid gid. Shared by the export and gviz shapes.
inline bool IsPinnedSheetUrl(const std::string& url, std::string_view tail, std::string_view key,
                             std::string_view value) {
    ParsedUrl parsed;
    if (!ParseUrl(url, parsed)) {
        return false;
    }
    if (parsed.scheme != "https" || parsed.host != "docs.google.com" ||
        (!parsed.port.empty() && parsed.port != "443")) {
        return false;
    }
    const std::string prefix = "/spreadsheets/d/";
    if (parsed.path.rfind(prefix, 0) != 0) {
        return false;
    }
    const std::size_t id_start = prefix.size();
    const std::size_t slash = parsed.path.find('/', id_start);
    if (slash == std::string::npos || parsed.path.substr(slash) != tail) {
        return false;
    }
    const std::string_view id(parsed.path.data() + id_start, slash - id_start);
    if (!ValidSpreadsheetId(id) || !HasQueryParam(parsed.query, key, value)) {
        return false;
    }
    std::string gid;
    if (!HasQueryKeyValue(parsed.query, "gid", gid) || !ValidGid(gid)) {
        return false;
    }
    return true;
}

// Accepts only the pinned CSV export URL shape:
// https://docs.google.com/spreadsheets/d/<id>/export?format=csv&gid=<gid>
inline bool IsExportUrl(const std::string& url) {
    return IsPinnedSheetUrl(url, "/export", "format", "csv");
}

// Accepts only the pinned gviz CSV URL shape (issue #249):
// https://docs.google.com/spreadsheets/d/<id>/gviz/tq?tqx=out:csv&gid=<gid>
inline bool IsGvizUrl(const std::string& url) {
    return IsPinnedSheetUrl(url, "/gviz/tq", "tqx", "out:csv");
}

// The start URL of a fetch: one of the two pinned shapes, both on docs.google.com.
inline bool IsSheetUrl(const std::string& url) {
    return IsExportUrl(url) || IsGvizUrl(url);
}

// Resolves a redirect Location: absolute HTTPS Google URL or an absolute path on the same
// HTTPS Google host. Every other form is rejected.
inline bool ResolveRedirect(const std::string& base, const std::string& location, std::string& out) {
    if (location.empty() || !UrlCharactersAllowed(location)) {
        return false;
    }
    ParsedUrl base_parsed;
    if (!ParseUrl(base, base_parsed) || base_parsed.scheme != "https") {
        return false;
    }
    std::string candidate;
    if (location.rfind("https://", 0) == 0) {
        candidate = location;
    } else if (location.rfind("http://", 0) == 0 || location.rfind("//", 0) == 0 ||
               location.find("://") != std::string::npos) {
        return false;
    } else if (location[0] == '/') {
        candidate = "https://" + base_parsed.host;
        if (!base_parsed.port.empty()) {
            candidate += ":" + base_parsed.port;
        }
        candidate += location;
    } else {
        return false;
    }
    ParsedUrl parsed;
    if (!ParseUrl(candidate, parsed)) {
        return false;
    }
    if (parsed.scheme != "https" || !IsGoogleHost(parsed.host) ||
        (!parsed.port.empty() && parsed.port != "443")) {
        return false;
    }
    out = candidate;
    return true;
}

// Delta-seconds Retry-After, trimmed and capped. An invalid header becomes zero.
inline int ParseRetryAfterMs(const std::string& header) {
    std::size_t begin = 0;
    std::size_t end = header.size();
    while (begin < end && (header[begin] == ' ' || header[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (header[end - 1] == ' ' || header[end - 1] == '\t')) {
        --end;
    }
    if (begin == end) {
        return 0;
    }
    std::int64_t seconds = 0;
    for (std::size_t i = begin; i < end; ++i) {
        const char c = header[i];
        if (c < '0' || c > '9') {
            return 0;
        }
        seconds = seconds * 10 + (c - '0');
        if (seconds * 1000 >= kRetryAfterCapMs) {
            return kRetryAfterCapMs;
        }
    }
    const std::int64_t ms = seconds * 1000;
    if (ms >= kRetryAfterCapMs) {
        return kRetryAfterCapMs;
    }
    return static_cast<int>(ms);
}

inline int PollDelayMs(int jitter_permille) {
    const int jitter =
        std::clamp(jitter_permille, -kPollJitterMaxPermille, kPollJitterMaxPermille);
    const int delta = static_cast<int>((static_cast<std::int64_t>(kPollIntervalMs) * jitter) / 1000);
    return kPollIntervalMs + delta;
}

// Exponential retry delay after throttling; never longer than kRetryAfterCapMs.
inline int ThrottleDelayMs(int consecutive, int retry_after_ms) {
    const int count = std::max(1, consecutive);
    std::int64_t backoff = kRetryBaseMs;
    for (int i = 1; i < count && backoff < kRetryAfterCapMs; ++i) {
        backoff *= 2;
    }
    backoff = std::min<std::int64_t>(backoff, kRetryAfterCapMs);
    const std::int64_t after = std::clamp(retry_after_ms, 0, kRetryAfterCapMs);
    return static_cast<int>(std::min<std::int64_t>(kRetryAfterCapMs, std::max(backoff, after)));
}

// OpenSSL X509 verify result codes (x509_vfy.h) classified into distinct failures.
inline bool IsClockVerifyCode(int code) {
    return code == 9 || code == 10; // CERT_NOT_YET_VALID, CERT_HAS_EXPIRED
}

inline bool IsCaOutdatedVerifyCode(int code) {
    switch (code) {
    case 2:  // UNABLE_TO_GET_ISSUER_CERT
    case 13: // ERROR_IN_CERT_NOT_BEFORE_FIELD
    case 14: // ERROR_IN_CERT_NOT_AFTER_FIELD
    case 18: // DEPTH_ZERO_SELF_SIGNED_CERT
    case 19: // SELF_SIGNED_CERT_IN_CHAIN
    case 20: // UNABLE_TO_GET_ISSUER_CERT_LOCALLY
    case 21: // UNABLE_TO_VERIFY_LEAF_SIGNATURE
    case 24: // INVALID_CA
    case 27: // CERT_UNTRUSTED
        return true;
    default:
        return false;
    }
}

struct ResponseBuffer {
    std::string bytes;
    std::size_t limit = kMaxResponseBytes;
    bool overflow = false;

    bool Append(const char* data, std::size_t size) {
        if (overflow) {
            return false;
        }
        if (size > limit || bytes.size() > limit - size) {
            overflow = true;
            return false;
        }
        bytes.append(data, size);
        return true;
    }
};

enum class Failure {
    None = 0,
    Disabled,
    InvalidConfig,
    InvalidUrl,
    CaMissing,
    CaOutdated,
    ClockInvalid,
    TlsFailure,
    SharingRevoked,
    Throttled,
    NetworkLost,
    DeadlineExceeded,
    ResponseTooLarge,
    RedirectRejected,
    RedirectLimit,
    HttpStatus,
    CsvInvalid,
    Busy,
};

inline const char* FailureName(Failure failure) {
    switch (failure) {
    case Failure::None:
        return "none";
    case Failure::Disabled:
        return "disabled";
    case Failure::InvalidConfig:
        return "invalid_config";
    case Failure::InvalidUrl:
        return "invalid_url";
    case Failure::CaMissing:
        return "ca_missing";
    case Failure::CaOutdated:
        return "ca_outdated";
    case Failure::ClockInvalid:
        return "clock_invalid";
    case Failure::TlsFailure:
        return "tls_failure";
    case Failure::SharingRevoked:
        return "sharing_revoked";
    case Failure::Throttled:
        return "throttled";
    case Failure::NetworkLost:
        return "network_lost";
    case Failure::DeadlineExceeded:
        return "deadline_exceeded";
    case Failure::ResponseTooLarge:
        return "response_too_large";
    case Failure::RedirectRejected:
        return "redirect_rejected";
    case Failure::RedirectLimit:
        return "redirect_limit";
    case Failure::HttpStatus:
        return "http_status";
    case Failure::CsvInvalid:
        return "csv_invalid";
    case Failure::Busy:
        return "busy";
    }
    return "unknown";
}

} // namespace Eden::TileFilter
