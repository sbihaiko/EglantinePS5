// SPDX-License-Identifier: GPL-3.0-or-later
// Single-tile visibility write, journal and restore (spec #195, issue #208, Spike 4). Pure logic:
// the SQLite and file work sits behind the Store interface, so the host check runs without a console.
#pragma once

#include "visibility_plan.h"

#include <cstddef>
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
inline constexpr const char* kRetireSwitch = "EDEN_VISIBILITY_JOURNAL_RETIRE";
inline constexpr const char* kIdentitySwitch = "EDEN_VISIBILITY_DB_IDENTITY";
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
    std::string identity;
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
    retire_failed,
    database_replaced,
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
    virtual bool RetireJournal() = 0;
    // The file identity of the database; empty when the store does not report one.
    virtual std::string Identity() { return {}; }
};

namespace detail {

inline bool IsIdentifierChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

inline bool IsDigit(char c) { return c >= '0' && c <= '9'; }

inline bool IsBinary(int value) { return value == kHidden || value == kVisible; }

} // namespace detail

// A title ID is PPSA or CUSA with five digits. With allowlist on (issue #243), an ID of
// VisibilityPlan::kAllowlistedTitles is also valid. Every other ID is bad_title. A protected app is
// refused unless allow_protected is set; only the batch sets it (issue #255), never the single-tile write.
inline TargetError ValidateTarget(std::string_view suffix, std::string_view title_id, Target& target,
                                  bool allowlist = false, bool allow_protected = false) {
    if (suffix.empty() || suffix.size() > 64) return TargetError::bad_suffix;
    for (char c : suffix)
        if (!detail::IsIdentifierChar(c)) return TargetError::bad_suffix;
    if (!(allowlist && VisibilityPlan::IsAllowlisted(title_id))) {
        if (title_id.size() != 9) return TargetError::bad_title;
        const std::string_view prefix = title_id.substr(0, 4);
        if (prefix != "PPSA" && prefix != "CUSA") return TargetError::bad_title;
        for (std::size_t i = 4; i < title_id.size(); ++i)
            if (!detail::IsDigit(title_id[i])) return TargetError::bad_title;
    }
    if (!allow_protected && VisibilityPlan::IsProtected(title_id)) return TargetError::protected_title;
    target.suffix = std::string(suffix);
    target.table = "tbl_iconinfo_" + target.suffix;
    target.title_id = std::string(title_id);
    return TargetError::none;
}

inline std::string SelectSql(const Target& target) {
    return "SELECT visible FROM " + target.table + " WHERE " + kKeyColumn + " = ?1";
}

inline std::string UpdateSql(const Target& target) {
    return "UPDATE " + target.table + " SET visible = ?1 WHERE " + kKeyColumn + " = ?2 AND visible = ?3";
}

inline std::string SerializeJournal(const Journal& journal) {
    std::string text = std::string(kJournalHeader) + "\n";
    text += "database=" + journal.database + "\n";
    text += "snapshot=" + journal.snapshot + "\n";
    text += "suffix=" + journal.target.suffix + "\n";
    text += "title_id=" + journal.target.title_id + "\n";
    text += "old_visible=" + std::to_string(journal.old_visible) + "\n";
    text += "new_visible=" + std::to_string(journal.new_visible) + "\n";
    if (!journal.identity.empty()) text += "identity=" + journal.identity + "\n";
    text += "end\n";
    return text;
}

inline bool ParseJournal(std::string_view text, Journal& journal) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) return false;
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    constexpr std::string_view kKeys[] = {"database", "snapshot", "suffix",
                                          "title_id", "old_visible", "new_visible"};
    constexpr std::size_t kFieldLines = sizeof(kKeys) / sizeof(kKeys[0]);
    const bool has_identity = lines.size() == kFieldLines + 3;
    if ((lines.size() != kFieldLines + 2 && !has_identity) || lines.front() != kJournalHeader ||
        lines.back() != "end")
        return false;
    std::string_view values[kFieldLines];
    for (std::size_t i = 0; i < kFieldLines; ++i) {
        const std::string prefix = std::string(kKeys[i]) + "=";
        const std::string_view line = lines[i + 1];
        if (line.substr(0, prefix.size()) != prefix) return false;
        values[i] = line.substr(prefix.size());
    }
    std::string identity;
    if (has_identity) {
        const std::string_view line = lines[kFieldLines + 1];
        constexpr std::string_view kIdentityKey = "identity=";
        if (line.substr(0, kIdentityKey.size()) != kIdentityKey || line.size() == kIdentityKey.size())
            return false;
        identity = std::string(line.substr(kIdentityKey.size()));
    }
    if (values[0].empty() || values[1].empty()) return false;
    const auto binary = [](std::string_view value, int& out) {
        if (value == "0") out = kHidden;
        else if (value == "1") out = kVisible;
        else return false;
        return true;
    };
    if (!binary(values[4], journal.old_visible) || !binary(values[5], journal.new_visible))
        return false;
    // A restore accepts an allowlisted ID whatever the switch says now, so a write made with the
    // switch on can still be undone after the switch goes off.
    if (ValidateTarget(values[2], values[3], journal.target, true) != TargetError::none) return false;
    journal.database = std::string(values[0]);
    journal.snapshot = std::string(values[1]);
    journal.identity = identity;
    return true;
}

inline Report SingleTileWrite(Store& store, const std::string& database, const Target& target) {
    Report report;
    std::vector<int> before;
    if (!store.ReadRows(target, before) || before.size() != 1 || !detail::IsBinary(before[0]))
        return report;
    report.old_visible = before[0];
    if (report.old_visible == kHidden) {
        report.result = Result::ok;
        report.noop = true;
        return report;
    }
    if (!store.Snapshot(report.snapshot)) {
        report.result = Result::snapshot_failed;
        return report;
    }
    Journal journal;
    journal.database = database;
    journal.snapshot = report.snapshot;
    journal.target = target;
    journal.old_visible = report.old_visible;
    journal.new_visible = kHidden;
    journal.identity = store.Identity();
    if (!store.WriteJournal(journal)) {
        report.result = Result::journal_failed;
        return report;
    }
    if (!store.Begin()) {
        report.result = Result::transaction_failed;
        return report;
    }
    int changed = 0;
    if (!store.UpdateVisible(target, kHidden, report.old_visible, changed)) {
        store.Rollback();
        report.result = Result::transaction_failed;
        return report;
    }
    if (changed != 1) {
        store.Rollback();
        report.result = Result::rows_changed_mismatch;
        return report;
    }
    if (!store.Commit()) {
        store.Rollback();
        report.result = Result::commit_failed;
        return report;
    }
    std::vector<int> after;
    if (!store.ReadRows(target, after) || after.size() != 1) {
        report.result = Result::verify_failed;
        return report;
    }
    report.read_back = after[0];
    report.result = after[0] == kHidden ? Result::ok : Result::verify_failed;
    return report;
}

inline Report RestoreRows(Store& store, const Journal& journal) {
    Report report;
    std::vector<int> current;
    if (!store.ReadRows(journal.target, current) || current.size() != 1 ||
        !detail::IsBinary(current[0]))
        return report;
    report.old_visible = current[0];
    if (current[0] == journal.old_visible) {
        report.result = Result::ok;
        report.noop = true;
        report.read_back = current[0];
        return report;
    }
    if (current[0] != journal.new_visible) return report;
    if (!store.Snapshot(report.snapshot)) {
        report.result = Result::snapshot_failed;
        return report;
    }
    if (!store.Begin()) {
        report.result = Result::transaction_failed;
        return report;
    }
    int changed = 0;
    if (!store.UpdateVisible(journal.target, journal.old_visible, journal.new_visible, changed)) {
        store.Rollback();
        report.result = Result::transaction_failed;
        return report;
    }
    if (changed != 1) {
        store.Rollback();
        report.result = Result::rows_changed_mismatch;
        return report;
    }
    if (!store.Commit()) {
        store.Rollback();
        report.result = Result::commit_failed;
        return report;
    }
    std::vector<int> after;
    if (!store.ReadRows(journal.target, after) || after.size() != 1) {
        report.result = Result::verify_failed;
        return report;
    }
    report.read_back = after[0];
    report.result = after[0] == journal.old_visible ? Result::ok : Result::verify_failed;
    return report;
}

// A restore that ends with the journaled old value retires its journal, so a later restore cannot
// undo a change that the owner made after this one. A journal that recorded a database identity
// refuses a restore into a different database file.
inline Report RestoreFromJournal(Store& store, const Journal& journal) {
    if (!journal.identity.empty() && store.Identity() != journal.identity) {
        Report report;
        report.result = Result::database_replaced;
        return report;
    }
    Report report = RestoreRows(store, journal);
    if (report.result == Result::ok && !store.RetireJournal())
        report.result = Result::retire_failed;
    return report;
}

} // namespace Eden::VisibilityWrite
