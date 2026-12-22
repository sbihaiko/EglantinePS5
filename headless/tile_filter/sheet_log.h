// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sheet_policy.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace Eden::TileFilter {

struct LogRecord {
    std::int64_t timestamp = 0;
    std::string elf_sha256;
    std::string ca_source;
    std::string event;
    std::string error;
    int status = 0;
    int attempt = 0;
    int retry_after_ms = 0;
    std::string detail;
    std::size_t bytes = 0;
    std::string validation = "not_run";
    // Issue #249: set on a transport failure only. Appends peer, os_errno and curl_error.
    bool transport_failed = false;
    std::string peer;
    long os_errno = 0;
    std::string curl_error;
};

// One line field, printable ASCII only, bounded. Never splits a log line.
inline std::string SanitizeLogValue(std::string_view value, std::size_t max_length = 160) {
    std::string out;
    out.reserve(std::min(value.size(), max_length));
    for (unsigned char c : value) {
        if (out.size() >= max_length) {
            break;
        }
        if (c <= 0x20 || c >= 0x7f) {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty()) {
        out = "-";
    }
    return out;
}

// Log schema is append-only: never rename, remove or reorder a field.
// Fixed order: ts, elf_sha256, ca_source, event, error, status, attempt, retry_after_ms,
// detail, bytes, validation. Add any new field after validation. A transport failure
// (issue #249) appends peer, os_errno and curl_error after validation.
inline std::string FormatLogLine(const LogRecord& record) {
    std::string line = kLogPrefix;
    line += " ts=";
    line += std::to_string(record.timestamp);
    line += " elf_sha256=";
    line += SanitizeLogValue(record.elf_sha256);
    line += " ca_source=";
    line += SanitizeLogValue(record.ca_source);
    line += " event=";
    line += SanitizeLogValue(record.event);
    line += " error=";
    line += SanitizeLogValue(record.error);
    line += " status=";
    line += std::to_string(record.status);
    line += " attempt=";
    line += std::to_string(record.attempt);
    line += " retry_after_ms=";
    line += std::to_string(record.retry_after_ms);
    line += " detail=";
    line += SanitizeLogValue(record.detail);
    line += " bytes=";
    line += std::to_string(record.bytes);
    line += " validation=";
    line += SanitizeLogValue(record.validation);
    if (record.transport_failed) {
        line += " peer=";
        line += SanitizeLogValue(record.peer);
        line += " os_errno=";
        line += std::to_string(record.os_errno);
        line += " curl_error=";
        line += SanitizeLogValue(record.curl_error, 256);
    }
    return line;
}

} // namespace Eden::TileFilter
