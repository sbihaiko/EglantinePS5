// SPDX-License-Identifier: GPL-3.0-or-later
// Console adapter of the apply-once batch: apply-once, status, disable and restore (spec #195, issue
// #239). The batch logic sits in visibility_apply.h; this file binds it to SQLite, the lock and the files.
#pragma once
#include "switch.h"
#include "../visibility_plan.h"

#include <string>
#include <vector>

namespace Eden::VisibilityApply {
class Gate;
} // namespace Eden::VisibilityApply

namespace Eden::TileFilter {

struct ApplyOptions {
    std::string database_path;
    std::string output_dir;
    std::string cache_path;
    std::string matrix_path;
    std::string operation;
    // EDEN_VISIBILITY_OWNERSHIP (issue #251): read and write the ownership ledger kApplyOwnedFile.
    bool ownership = false;
    // EDEN_VISIBILITY_UNLISTED_HIDDEN (issue #256): the canonical user IDs whose unmapped game tiles hide.
    std::vector<std::string> unlisted_users;
    // EDEN_VISIBILITY_PROTECTED_FOLLOW (issue #255): the protected app follows the matrix behind the
    // all-users guard.
    bool protected_follow = false;
    // EDEN_VISIBILITY_SKIP_ROW_COUNT (issue #301): a title with no row or two rows is skipped, not a conflict.
    bool skip_row_count = false;
};

// Each command prints its TILE_FILTER lines and appends them to the apply log. Each returns 0 on success.
int RunApplyOnce(const ApplyOptions& options, const VisibilityPlan::Mapping& mapping,
                 const std::vector<std::string>& users);
// The same batch on an export already in memory, for the sync step (issue #240). options.matrix_path is
// not read. The watch mode (issue #241) passes the reconcile ledger as gate; the default is no gate.
int RunApplyOnceCsv(const ApplyOptions& options, const std::string& csv,
                    const VisibilityPlan::Mapping& mapping, const std::vector<std::string>& users,
                    VisibilityApply::Gate* gate = nullptr);
int RunStatus(const ApplyOptions& options);
int RunDisable(const ApplyOptions& options);
int RunApplyRestore(const ApplyOptions& options, const std::string& operation);
// Restores every recorded operation, newest first, and stops at the first one that does not restore.
int RunRestoreAll(const ApplyOptions& options);

} // namespace Eden::TileFilter
