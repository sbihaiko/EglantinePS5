// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only inspect mode of the tile filter payload (spec #195, issue #203, Spike 2).
#pragma once
#include <string>
#include <vector>

namespace Eden::TileFilter {

struct InspectOptions {
    std::string database_path;
    std::string output_dir;
    bool visibility_plan = false;
    bool visibility_native = false;
    // EDEN_VISIBILITY_ALLOWLIST (issue #243): the catalog accepts allowlisted native title IDs.
    bool visibility_allowlist = false;
    // EDEN_VISIBILITY_UNLISTED_HIDDEN (issue #256): the plan lists these users' tables in the snapshot.
    std::vector<std::string> visibility_unlisted;
    std::string visibility_catalog;
    std::string visibility_cache;
};

struct InspectResult {
    bool ok = false;
    bool live_database_read_only = false;
    bool backup_completed = false;
    bool integrity_ok = false;
    int backup_pages = 0;
    int backup_retries = 0;
    std::string snapshot_path;
    std::string log_path;
    std::string error;
};

// Opens database_path with SQLITE_OPEN_READONLY, copies it through sqlite3_backup into
// output_dir/app-snapshot.db (through a temporary file renamed into place), checks the
// snapshot and writes output_dir/inspect.log. The live database is never written.
InspectResult Inspect(const InspectOptions& options);

} // namespace Eden::TileFilter
