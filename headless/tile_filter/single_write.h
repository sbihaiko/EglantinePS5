// SPDX-License-Identifier: GPL-3.0-or-later
// SQLite adapter of the single-tile visibility write and its restore (spec #195, issue #208).
#pragma once
#include <string>

namespace Eden::TileFilter {

struct SingleWriteOptions {
    std::string database_path;
    std::string output_dir;
    std::string suffix;
    std::string title_id;
    // EDEN_VISIBILITY_ALLOWLIST (issue #243), read once at start: also accept an allowlisted title ID.
    bool allowlist = false;
};

// Sets visible = 0 on one row after a durable snapshot and a durable journal. Returns 0 when the row ends hidden.
int RunSingleTileWrite(const SingleWriteOptions& options);

// Puts back the old value that the journal in output_dir recorded. Returns 0 when the row ends as journaled.
int RunRestore(const std::string& output_dir);

// Writes one row hidden, samples its visible value and the app.db writers for one minute, then restores
// the row through the journal. The case label names the trigger under test. The delay value (0 to 600
// seconds, empty for none) waits before the row is read. With detach, the parent exits 0 at once and the
// child logs its pid and exit code to the measure log. Returns 0 when the row ends visible.
int RunMeasure(const SingleWriteOptions& options, const std::string& case_label,
               const std::string& delay_value, bool detach);

} // namespace Eden::TileFilter
