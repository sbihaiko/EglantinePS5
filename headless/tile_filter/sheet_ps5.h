// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sheet_fetch.h"

#include <string>

namespace Eden::TileFilter {

// Reads EDEN_TILE_FILTER_FETCH once and builds the pinned sheet URL for the endpoint and the
// CA source. The caller reads EDEN_TILE_FILTER_SHEET_ENDPOINT next to the sheet id and gid.
// Call once at start of the resident ELF; the returned config is copied into the client.
SheetConfig SheetPs5Config(SheetEndpoint endpoint, const std::string& spreadsheet_id,
                           const std::string& gid, const std::string& elf_sha256);

// PS5 libcurl transport with OpenSSL verification, the console CA file list, firmware
// wall clock and monotonic clock. The log sink defaults to stderr and the kernel log.
Runtime SheetPs5Runtime(const SheetConfig& config, LogSink log = {});

// One HTTPS request with libcurl. No redirects are followed here; the caller enforces the
// Google-host policy. TLS verification is always on.
TransportResponse SheetPs5Transport(const TransportRequest& request);

} // namespace Eden::TileFilter
