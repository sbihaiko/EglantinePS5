// SPDX-License-Identifier: GPL-3.0-or-later
// Single-tile visibility write, journal and restore (spec #195, issue #208, Spike 4). Pure logic:
// the SQLite and file work sits behind the Store interface, so the host check runs without a console.
#pragma once

#include "visibility_plan.h"

#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityWrite {

inline constexpr const char* kSwitch = "EDEN_VISIBILITY_WRITE";
inline constexpr const char* kUserSwitch = "EDEN_VISIBILITY_WRITE_USER";
inline constexpr const char* kTitleSwitch = "EDEN_VISIBILITY_WRITE_TITLE";
inline constexpr const char* kKeyColumn = "titleId";
inline constexpr const char* kVisibleColumn = "visible";
inline constexpr const char* kJournalHeader = "eglantineps5-tile-filter-journal 1";
inline constexpr int kVisible = 1;
inline constexpr int kHidden = 0;

struct Target {
    std::string suffix;
    std::string table;
    std::string title_id;
};

enum class TargetError { none, bad_suffix, bad_title, protected_title };

struct Journal {
    std::string database;
    std::string snapshot;
    Target target;
    int old_visible = kVisible;
    int new_visible = kHidden;
};

enum class Result {
    ok,
    precondition_failed,
    snapshot_failed,
    journal_failed,
    transaction_failed,
    rows_changed_mismatch,
    commit_failed,
    verify_failed,
};

struct Report {
    Result result = Result::precondition_failed;
    int old_visible = -1;
    int read_back = -1;
    bool noop = false;
    std::string snapshot;
};

class Store {
public:
    virtual ~Store() = default;
    virtual bool Snapshot(std::string& snapshot_path) = 0;
    virtual bool ReadRows(const Target& target, std::vector<int>& visible_values) = 0;
    virtual bool WriteJournal(const Journal& journal) = 0;
    virtual bool Begin() = 0;
    virtual bool UpdateVisible(const Target& target, int new_value, int expected_value,
                               int& changed) = 0;
    virtual bool Commit() = 0;
    virtual void Rollback() = 0;
};

inline TargetError ValidateTarget(std::string_view, std::string_view, Target&) {
    return TargetError::bad_suffix;
}

inline std::string SelectSql(const Target&) { return {}; }

inline std::string UpdateSql(const Target&) { return {}; }

inline std::string SerializeJournal(const Journal&) { return {}; }

inline bool ParseJournal(std::string_view, Journal&) { return false; }

inline Report SingleTileWrite(Store&, const std::string&, const Target&) { return {}; }

inline Report RestoreFromJournal(Store&, const Journal&) { return {}; }

} // namespace Eden::VisibilityWrite
