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
};

// Sets visible = 0 on one row after a durable snapshot and a durable journal. Returns 0 when the row ends hidden.
int RunSingleTileWrite(const SingleWriteOptions& options);

// Puts back the old value that the journal in output_dir recorded. Returns 0 when the row ends as journaled.
int RunRestore(const std::string& output_dir);

// Writes one row hidden, samples its visible value and the app.db writers for one minute, then restores
// the row through the journal. The case label names the trigger under test. Returns 0 when the row ends visible.
int RunMeasure(const SingleWriteOptions& options, const std::string& case_label);

} // namespace Eden::TileFilter
