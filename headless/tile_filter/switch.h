// SPDX-License-Identifier: GPL-3.0-or-later
// Switches and paths of the resident tile filter payload (spec #195, issue #203).
// EDEN_TILE_FILTER is read once at start, before any work: unset, empty or 0 is off, and
// "inspect" takes a read-only sqlite3_backup snapshot of the live app.db.
#pragma once

namespace Eden::TileFilter {

inline constexpr const char* kModeSwitch = "EDEN_TILE_FILTER";
inline constexpr const char* kDatabaseSwitch = "EDEN_TILE_FILTER_DB";
inline constexpr const char* kOutputSwitch = "EDEN_TILE_FILTER_OUT";
inline constexpr const char* kInspectMode = "inspect";
// EDEN_TILE_FILTER=fetch runs one HTTPS fetch of the pinned sheet export and logs it. The sheet
// is named by the two switches below; EDEN_TILE_FILTER_FETCH must also be set, as for the poller.
inline constexpr const char* kFetchMode = "fetch";
inline constexpr const char* kSheetIdSwitch = "EDEN_TILE_FILTER_SHEET_ID";
inline constexpr const char* kGidSwitch = "EDEN_TILE_FILTER_GID";
// The documented path of the console's tile database. EDEN_TILE_FILTER_DB overrides it if the
// firmware 11.20 layout differs.
inline constexpr const char* kDefaultDatabase = "/system_data/priv/mms/app.db";
inline constexpr const char* kDefaultOutputDir = "/data/eglantineps5/tile-filter";
// The visibility plan (spec #195, issue #207) reads EDEN_VISIBILITY_PLAN once at start. The local
// catalog and the cached matrix export are the owner's files on the console.
inline constexpr const char* kCatalogSwitch = "EDEN_VISIBILITY_CATALOG";
inline constexpr const char* kCacheSwitch = "EDEN_VISIBILITY_CSV";
// Native PS5 and PS4 games (issue #233) are planned only when this switch is set, read once at start.
inline constexpr const char* kNativeSwitch = "EDEN_VISIBILITY_NATIVE";
// Forwarder folders are read from the homebrew root only; a tile under another mount is not planned.
inline constexpr const char* kForwarderRoot = "/data/homebrew";
inline constexpr const char* kSnapshotFile = "app-snapshot.db";
inline constexpr const char* kLogFile = "inspect.log";
// The single-tile write (issue #208) runs in write mode only, and only when EDEN_VISIBILITY_WRITE is on.
inline constexpr const char* kWriteMode = "write";
inline constexpr const char* kWriteSnapshotPrefix = "visibility-write-snapshot-";
inline constexpr const char* kWriteJournalFile = "visibility-write.journal";
inline constexpr const char* kWriteLogFile = "visibility-write.log";
// The writer measurement (issue #237) runs in measure mode only, and only when EDEN_VISIBILITY_MEASURE
// and EDEN_VISIBILITY_WRITE are both on. It logs to its own file in the output directory.
inline constexpr const char* kMeasureMode = "measure";
inline constexpr const char* kMeasureLogFile = "visibility-measure.log";
// The apply-once command (spec #195, issue #239) runs only when EDEN_VISIBILITY_APPLY is 1, read once
// at start. The matrix export is read from EDEN_VISIBILITY_MATRIX_FILE and cached at EDEN_VISIBILITY_CSV.
// restore takes its operation from EDEN_TILE_FILTER_OPERATION.
inline constexpr const char* kApplySwitch = "EDEN_VISIBILITY_APPLY";
inline constexpr const char* kMatrixSwitch = "EDEN_VISIBILITY_MATRIX_FILE";
inline constexpr const char* kOperationSwitch = "EDEN_TILE_FILTER_OPERATION";
inline constexpr const char* kApplyOnceMode = "apply-once";
inline constexpr const char* kStatusMode = "status";
inline constexpr const char* kDisableMode = "disable";
inline constexpr const char* kRestoreMode = "restore";
// restore-all (issue #239) runs only when EDEN_VISIBILITY_RESTORE_ALL is 1, read once at start.
inline constexpr const char* kRestoreAllSwitch = "EDEN_VISIBILITY_RESTORE_ALL";
inline constexpr const char* kRestoreAllMode = "restore-all";
inline constexpr const char* kApplyRecordFile = "apply-record.txt";
// Each batch also keeps its own record, and the index lists the operations in the order they ran.
inline constexpr const char* kApplyRecordPrefix = "apply-record-";
inline constexpr const char* kApplyIndexFile = "apply-index.txt";
inline constexpr const char* kApplySentinelFile = "apply-disabled";
inline constexpr const char* kApplyLockFile = "apply.lock";
inline constexpr const char* kApplyLogFile = "apply.log";
inline constexpr const char* kApplySnapshotPrefix = "apply-snapshot-";
// The ownership ledger (issue #251) is read and written only when EDEN_VISIBILITY_OWNERSHIP is on, read
// once at start. Off, the batch only hides, as before. On, a committed batch records each row it hid,
// and a later matrix may show such a row again.
inline constexpr const char* kOwnershipSwitch = "EDEN_VISIBILITY_OWNERSHIP";
inline constexpr const char* kApplyOwnedFile = "apply-owned.txt";
// EDEN_VISIBILITY_SKIP_ROW_COUNT (issue #301) is read once at start. Off, a title with no row or with two
// rows refuses the whole batch; on, that title is skipped and the other rows apply.
inline constexpr const char* kSkipRowCountSwitch = "EDEN_VISIBILITY_SKIP_ROW_COUNT";
// EDEN_TILE_FILTER=sync (issue #240) fetches the sheet export once with the fetch switches above, then
// runs apply-once on the fetched or the cached matrix. It runs only when EDEN_VISIBILITY_APPLY is 1.
inline constexpr const char* kSyncMode = "sync";
// EDEN_TILE_FILTER=autoload (issue #216) is the start path of the console autoloader. It runs
// apply-once behind the autoload gate, only when EDEN_VISIBILITY_AUTOLOAD and EDEN_VISIBILITY_APPLY are
// both on. The gate keeps its failed-start counter and its log in the output directory.
inline constexpr const char* kAutoloadMode = "autoload";
inline constexpr const char* kAutoloadCounterFile = "autoload-attempts.txt";
inline constexpr const char* kAutoloadLogFile = "autoload.log";
// EDEN_TILE_FILTER=watch (issue #241) repeats the sync step on the poll schedule until the sentinel
// file exists. It runs only when EDEN_VISIBILITY_APPLY and EDEN_TILE_FILTER_FETCH are 1. The reconcile
// tick runs only when EDEN_VISIBILITY_RECONCILE is 1, read once at start.
inline constexpr const char* kWatchMode = "watch";
inline constexpr const char* kReconcileSwitch = "EDEN_VISIBILITY_RECONCILE";

} // namespace Eden::TileFilter
