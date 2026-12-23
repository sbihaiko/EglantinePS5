// SPDX-License-Identifier: GPL-3.0-or-later
// apply-once for the full visibility matrix (spec #195, issue #211). Pure logic: the SQLite, lock and
// file work sits behind the Store interface, so the host check runs without a console. The network
// fetch happens before the batch takes the lock, because the batch receives only the cached matrix.
#pragma once

#include "visibility_matrix.h"
#include "visibility_plan.h"
#include "visibility_write.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eden::VisibilityApply {

namespace VW = Eden::VisibilityWrite;

inline constexpr const char* kBatchHeader = "eglantineps5-tile-filter-batch 1";
inline constexpr const char* kOwnedHeader = "eglantineps5-tile-filter-owned 1";
inline constexpr int kLockTimeoutMs = 3000;
inline constexpr std::uint64_t kFreeSpaceMarginBytes = 1024 * 1024;
inline constexpr std::size_t kKeepSnapshots = 8;

struct Desired {
    std::string suffix;
    std::string title_id;
    int visible = VW::kVisible;
};

struct Observed {
    std::string suffix;
    std::string title_id;
    int rows = 0;
    int visible = -1;
    bool owned = false;

    bool operator==(const Observed&) const = default;
};

struct Change {
    std::string suffix;
    std::string title_id;
    int from = VW::kVisible;
    int to = VW::kHidden;
};

enum class Conflict { row_count, invalid_value, invalid_target, persistent_rewrite };

struct ConflictRow {
    std::string suffix;
    std::string title_id;
    Conflict conflict = Conflict::row_count;
};

// Issue #301: a title whose row count is not one, skipped with the skip switch on. reason is no_row or
// multiple_rows.
struct SkippedRow {
    std::string suffix;
    std::string title_id;
    std::string reason;
};

struct PlanResult {
    std::vector<Change> changes;
    std::vector<ConflictRow> conflicts;
    std::vector<SkippedRow> skipped;
    // Rows that were checked and need no change.
    std::size_t unchanged = 0;
};

enum class Result {
    ok,
    disabled,
    stopped_by_sentinel,
    lock_timeout,
    observe_failed,
    conflict,
    no_space,
    cache_failed,
    snapshot_failed,
    journal_failed,
    transaction_failed,
    revalidate_failed,
    rows_changed_mismatch,
    commit_failed,
    verify_failed,
    journal_mode_changed,
    database_replaced,
    // Issue #251: the rows committed, but the ownership ledger write failed.
    ledger_failed,
    // Issue #301: with the skip on, no planned row was changed or confirmed, so the batch is not a good apply.
    no_row_applied,
};

// The ownership ledger (issue #251): the "<suffix>|<title_id>" rows that a committed batch of this
// filter changed from visible to hidden. A set keeps the rows sorted and unique.
using OwnedRows = std::set<std::string>;

struct BatchJournal {
    std::string database;
    std::string snapshot;
    std::string operation;
    std::vector<Change> changes;
    std::string identity;
};

class Store {
public:
    virtual ~Store() = default;
    virtual bool AcquireLock(int timeout_ms) = 0;
    virtual void ReleaseLock() = 0;
    virtual bool SentinelPresent() = 0;
    virtual bool ReadSpace(std::uint64_t& free_bytes, std::uint64_t& database_bytes) = 0;
    virtual bool JournalMode(std::string& mode) = 0;
    virtual bool Observe(const std::string& suffix, const std::string& title_id, Observed& observed) = 0;
    virtual bool WriteCache(const std::string& csv) = 0;
    virtual bool Snapshot(std::string& snapshot_path) = 0;
    virtual bool WriteJournal(const BatchJournal& journal) = 0;
    virtual bool Begin() = 0;
    virtual bool UpdateVisible(const Change& change, int& changed) = 0;
    virtual bool Commit() = 0;
    virtual void Rollback() = 0;
    virtual std::string Identity() { return {}; }
    // Called after a committed and verified batch (restore=false) or restore (restore=true), before it
    // returns. A store without the ownership ledger keeps nothing (issue #251).
    virtual bool UpdateOwned(const std::vector<Change>& /*changes*/, bool /*restore*/) { return true; }
    // Issue #256: the title ID of every row of the user's table, for EDEN_VISIBILITY_UNLISTED_HIDDEN. Read
    // before the batch takes the lock; the batch still observes each planned row under the lock.
    virtual bool ListTitles(const std::string& /*suffix*/, std::vector<std::string>& titles) {
        titles.clear();
        return true;
    }
};

namespace detail {

inline bool IsBinary(int value) { return value == VW::kHidden || value == VW::kVisible; }

inline bool BinaryValue(std::string_view text, int& value) {
    if (text == "0") value = VW::kHidden;
    else if (text == "1") value = VW::kVisible;
    else return false;
    return true;
}

inline bool Field(std::string_view line, std::string_view key, std::string_view& value) {
    if (line.substr(0, key.size()) != key) return false;
    value = line.substr(key.size());
    return !value.empty();
}

inline bool ParseChange(std::string_view text, Change& change, bool allow_protected) {
    const std::size_t first = text.find('|');
    if (first == std::string_view::npos) return false;
    const std::size_t second = text.find('|', first + 1);
    if (second == std::string_view::npos) return false;
    const std::size_t third = text.find('|', second + 1);
    if (third == std::string_view::npos || text.find('|', third + 1) != std::string_view::npos)
        return false;
    VW::Target target;
    // A batch record may hold an allowlisted ID (issue #243); a restore reads it whatever the switch says.
    // The protected app is valid only with allow_protected (issue #255).
    if (VW::ValidateTarget(text.substr(0, first), text.substr(first + 1, second - first - 1), target,
                           true, allow_protected) != VW::TargetError::none)
        return false;
    if (!BinaryValue(text.substr(second + 1, third - second - 1), change.from) ||
        !BinaryValue(text.substr(third + 1), change.to))
        return false;
    change.suffix = target.suffix;
    change.title_id = target.title_id;
    return true;
}

template <typename Row>
std::vector<Observed> Identities(const std::vector<Row>& rows) {
    std::vector<Observed> identities;
    for (const Row& row : rows) {
        Observed identity;
        identity.suffix = row.suffix;
        identity.title_id = row.title_id;
        identities.push_back(identity);
    }
    return identities;
}

inline bool ObserveRows(Store& store, std::vector<Observed>& rows) {
    for (Observed& row : rows) {
        Observed seen;
        if (!store.Observe(row.suffix, row.title_id, seen)) return false;
        seen.suffix = row.suffix;
        seen.title_id = row.title_id;
        row = seen;
    }
    return true;
}

class LockGuard {
public:
    explicit LockGuard(Store& store) : store_(store) {}
    ~LockGuard() { store_.ReleaseLock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    Store& store_;
};

} // namespace detail

inline std::string SerializeBatch(const BatchJournal& journal) {
    std::string text = std::string(kBatchHeader) + "\n";
    text += "database=" + journal.database + "\n";
    text += "snapshot=" + journal.snapshot + "\n";
    text += "operation=" + journal.operation + "\n";
    if (!journal.identity.empty()) text += "identity=" + journal.identity + "\n";
    for (const Change& change : journal.changes)
        text += "change=" + change.suffix + "|" + change.title_id + "|" +
                std::to_string(change.from) + "|" + std::to_string(change.to) + "\n";
    text += "end\n";
    return text;
}

// With allow_protected (EDEN_VISIBILITY_PROTECTED_FOLLOW, issue #255), a change may name the protected app.
inline bool ParseBatch(std::string_view text, BatchJournal& journal, bool allow_protected = false) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) return false;
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    if (lines.size() < 5 || lines.front() != kBatchHeader || lines.back() != "end") return false;
    BatchJournal parsed;
    std::string_view database, snapshot, operation;
    if (!detail::Field(lines[1], "database=", database) ||
        !detail::Field(lines[2], "snapshot=", snapshot) ||
        !detail::Field(lines[3], "operation=", operation))
        return false;
    parsed.database = std::string(database);
    parsed.snapshot = std::string(snapshot);
    parsed.operation = std::string(operation);
    std::size_t next = 4;
    std::string_view identity;
    if (detail::Field(lines[next], "identity=", identity)) {
        parsed.identity = std::string(identity);
        ++next;
    }
    for (std::size_t i = next; i + 1 < lines.size(); ++i) {
        std::string_view value;
        Change change;
        if (!detail::Field(lines[i], "change=", value) || !detail::ParseChange(value, change, allow_protected))
            return false;
        parsed.changes.push_back(change);
    }
    if (parsed.changes.empty()) return false;
    journal = std::move(parsed);
    return true;
}

inline std::string OwnedKey(std::string_view suffix, std::string_view title_id) {
    return std::string(suffix) + "|" + std::string(title_id);
}

inline std::string SerializeOwned(const OwnedRows& rows) {
    std::string text = std::string(kOwnedHeader) + "\n";
    for (const std::string& row : rows) text += row + "\n";
    text += "end\n";
    return text;
}

// False for a torn or corrupt ledger; rows is then empty, so the batch only hides. A ledger row of the
// protected app is valid only with allow_protected (EDEN_VISIBILITY_PROTECTED_FOLLOW, issue #255).
inline bool ParseOwned(std::string_view text, OwnedRows& rows, bool allow_protected = false) {
    rows.clear();
    OwnedRows parsed;
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) return false;
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    if (lines.size() < 2 || lines.front() != kOwnedHeader || lines.back() != "end") return false;
    for (std::size_t i = 1; i + 1 < lines.size(); ++i) {
        const std::string_view line = lines[i];
        const std::size_t bar = line.find('|');
        if (bar == std::string_view::npos || line.find('|', bar + 1) != std::string_view::npos) return false;
        VW::Target target;
        if (VW::ValidateTarget(line.substr(0, bar), line.substr(bar + 1), target, true, allow_protected) !=
            VW::TargetError::none)
            return false;
        parsed.insert(OwnedKey(target.suffix, target.title_id));
    }
    rows = std::move(parsed);
    return true;
}

// A row is owned only when the ledger holds it and it is the one row, hidden now.
inline bool IsOwned(const OwnedRows& rows, std::string_view suffix, std::string_view title_id,
                    int row_count, int visible) {
    return row_count == 1 && visible == VW::kHidden && rows.count(OwnedKey(suffix, title_id)) == 1;
}

// A batch adds each row it hid and drops each row it showed. A restore drops every row it names.
inline void RecordOwned(OwnedRows& rows, const std::vector<Change>& changes, bool restore) {
    for (const Change& change : changes) {
        const std::string key = OwnedKey(change.suffix, change.title_id);
        if (!restore && change.from == VW::kVisible && change.to == VW::kHidden) rows.insert(key);
        else rows.erase(key);
    }
}

// With allow_protected (issue #255), a row of the protected app is planned like any other row. With
// skip_row_count (issue #301), a title with no row or with two rows is skipped and does not refuse the batch.
inline PlanResult PlanChanges(const std::vector<Desired>& desired, const std::vector<Observed>& observed,
                              bool allow_protected = false, bool skip_row_count = false) {
    PlanResult plan;
    for (std::size_t i = 0; i < desired.size(); ++i) {
        const Desired& want = desired[i];
        const Observed& seen = observed[i];
        VW::Target target;
        // An allowlisted ID (issue #243) enters the plan only from a catalog parsed with
        // EDEN_VISIBILITY_ALLOWLIST on, so the batch accepts it here.
        if (VW::ValidateTarget(want.suffix, want.title_id, target, true, allow_protected) !=
            VW::TargetError::none) {
            plan.conflicts.push_back({want.suffix, want.title_id, Conflict::invalid_target});
            continue;
        }
        if (seen.rows != 1) {
            if (skip_row_count)
                plan.skipped.push_back({want.suffix, want.title_id, seen.rows == 0 ? "no_row" : "multiple_rows"});
            else
                plan.conflicts.push_back({want.suffix, want.title_id, Conflict::row_count});
            continue;
        }
        if (!detail::IsBinary(seen.visible)) {
            plan.conflicts.push_back({want.suffix, want.title_id, Conflict::invalid_value});
            continue;
        }
        if (want.visible == seen.visible) {
            ++plan.unchanged;
            continue;
        }
        if (want.visible == VW::kHidden)
            plan.changes.push_back({target.suffix, target.title_id, seen.visible, VW::kHidden});
        else if (seen.owned)
            plan.changes.push_back({target.suffix, target.title_id, VW::kHidden, VW::kVisible});
        else
            ++plan.unchanged;
    }
    return plan;
}

inline PlanResult PlanRestore(const BatchJournal& journal, const std::vector<Observed>& observed) {
    PlanResult plan;
    for (std::size_t i = 0; i < journal.changes.size(); ++i) {
        const Change& done = journal.changes[i];
        const Observed& seen = observed[i];
        if (seen.rows != 1) {
            plan.conflicts.push_back({done.suffix, done.title_id, Conflict::row_count});
            continue;
        }
        if (!detail::IsBinary(seen.visible)) {
            plan.conflicts.push_back({done.suffix, done.title_id, Conflict::invalid_value});
            continue;
        }
        if (seen.visible == done.from) continue;
        if (seen.visible != done.to) {
            plan.conflicts.push_back({done.suffix, done.title_id, Conflict::invalid_value});
            continue;
        }
        plan.changes.push_back({done.suffix, done.title_id, done.to, done.from});
    }
    return plan;
}

inline bool HasFreeSpace(std::uint64_t free_bytes, std::uint64_t database_bytes) {
    if (free_bytes < kFreeSpaceMarginBytes) return false;
    return database_bytes <= (free_bytes - kFreeSpaceMarginBytes) / 2;
}

struct BatchInput {
    std::string database;
    std::string operation;
    std::vector<Desired> desired;
};

struct BatchReport {
    Result result = Result::observe_failed;
    std::string operation;
    std::string snapshot;
    bool noop = false;
    std::vector<Change> changes;
    std::vector<ConflictRow> conflicts;
    // Issue #301: each skipped title once per reason.
    std::vector<SkippedRow> skipped;
    // Issue #255: the protected apps whose hide rows the all-users guard dropped.
    std::vector<std::string> protected_refused;
};

// Decides which planned rows a batch may write, and records what each batch changed.
class Gate {
public:
    virtual ~Gate() = default;
    virtual std::vector<Desired> Admit(const std::vector<Desired>& desired) = 0;
    virtual void Record(const BatchReport& report) = 0;
    // Called with the revision of each accepted export, before Admit (issue #241).
    virtual void Activated(std::uint64_t /*revision*/) {}
};

// Writes the changes in one transaction. The rows must match the planned rows before the write and
// hold the planned values after the commit. Any other value aborts the batch.
inline Result Transact(Store& store, const std::vector<Observed>& planned, const std::vector<Change>& changes) {
    if (!store.Begin()) return Result::transaction_failed;
    std::vector<Observed> seen = planned;
    if (!detail::ObserveRows(store, seen) || seen != planned) {
        store.Rollback();
        return Result::revalidate_failed;
    }
    for (const Change& change : changes) {
        int changed = 0;
        if (!store.UpdateVisible(change, changed)) {
            store.Rollback();
            return Result::transaction_failed;
        }
        if (changed != 1) {
            store.Rollback();
            return Result::rows_changed_mismatch;
        }
    }
    if (!store.Commit()) {
        store.Rollback();
        return Result::commit_failed;
    }
    std::vector<Observed> after = planned;
    if (!detail::ObserveRows(store, after)) return Result::verify_failed;
    for (std::size_t i = 0; i < planned.size(); ++i) {
        int expected = planned[i].visible;
        for (const Change& change : changes)
            if (change.suffix == planned[i].suffix && change.title_id == planned[i].title_id)
                expected = change.to;
        if (after[i].rows != 1 || after[i].visible != expected) return Result::verify_failed;
    }
    return Result::ok;
}

namespace detail {

// True when the user ends the batch with the row visible: a hide makes it hidden, and a show makes it
// visible only for an owned row, as PlanChanges decides.
inline bool EndsVisible(const Desired& want, const Observed& seen) {
    if (seen.rows != 1 || !IsBinary(seen.visible)) return false;
    if (want.visible == VW::kHidden) return false;
    return seen.visible == VW::kVisible || seen.owned;
}

// The all-users guard (issue #255): a protected app that the batch would leave hidden for every user of
// the plan keeps all its rows as they are. Its hide rows leave desired and observed, and its title ID
// goes to refused. A user outside the batch counts with the row it holds now.
inline bool GuardProtected(Store& store, const std::vector<std::string>& users,
                           std::vector<Desired>& desired, std::vector<Observed>& observed,
                           std::vector<std::string>& refused) {
    std::vector<std::string> titles;
    for (const Desired& want : desired)
        if (want.visible == VW::kHidden && VisibilityPlan::IsProtected(want.title_id) &&
            std::find(titles.begin(), titles.end(), want.title_id) == titles.end())
            titles.push_back(want.title_id);
    for (const std::string& title : titles) {
        std::vector<std::string> everyone = users;
        for (const Desired& want : desired)
            if (want.title_id == title && std::find(everyone.begin(), everyone.end(), want.suffix) == everyone.end())
                everyone.push_back(want.suffix);
        bool visible = false;
        for (const std::string& user : everyone) {
            bool in_batch = false;
            for (std::size_t i = 0; i < desired.size(); ++i) {
                if (desired[i].title_id != title || desired[i].suffix != user) continue;
                in_batch = true;
                if (EndsVisible(desired[i], observed[i])) visible = true;
            }
            if (in_batch) continue;
            Observed seen;
            if (!store.Observe(user, title, seen)) return false;
            if (seen.rows == 1 && seen.visible == VW::kVisible) visible = true;
        }
        if (visible) continue;
        refused.push_back(title);
        std::vector<Desired> kept_desired;
        std::vector<Observed> kept_observed;
        for (std::size_t i = 0; i < desired.size(); ++i) {
            if (desired[i].title_id == title && desired[i].visible == VW::kHidden) continue;
            kept_desired.push_back(desired[i]);
            kept_observed.push_back(observed[i]);
        }
        desired = std::move(kept_desired);
        observed = std::move(kept_observed);
    }
    return true;
}

} // namespace detail

inline std::vector<SkippedRow> UniqueSkips(const std::vector<SkippedRow>& skipped) {
    std::vector<SkippedRow> unique;
    for (const SkippedRow& row : skipped) {
        const bool listed = std::any_of(unique.begin(), unique.end(), [&row](const SkippedRow& known) {
            return known.title_id == row.title_id && known.reason == row.reason;
        });
        if (!listed) unique.push_back(row);
    }
    return unique;
}

// With protected_follow on (EDEN_VISIBILITY_PROTECTED_FOLLOW, issue #255), the batch accepts the protected
// app behind the all-users guard. users lists every console user of the plan. With skip_row_count on
// (issue #301), the batch writes only the rows that have one row, and it is no good apply when it changes
// or confirms none of them.
inline BatchReport ApplyBatch(Store& store, const BatchInput& input, bool protected_follow = false,
                              const std::vector<std::string>& users = {}, bool skip_row_count = false) {
    BatchReport report;
    report.operation = input.operation;
    if (store.SentinelPresent()) {
        report.result = Result::stopped_by_sentinel;
        return report;
    }
    if (!store.AcquireLock(kLockTimeoutMs)) {
        report.result = Result::lock_timeout;
        return report;
    }
    detail::LockGuard guard(store);
    std::vector<Observed> observed = detail::Identities(input.desired);
    if (!detail::ObserveRows(store, observed)) {
        report.result = Result::observe_failed;
        return report;
    }
    std::vector<Desired> desired = input.desired;
    if (protected_follow &&
        !detail::GuardProtected(store, users, desired, observed, report.protected_refused)) {
        report.result = Result::observe_failed;
        return report;
    }
    const PlanResult plan = PlanChanges(desired, observed, protected_follow, skip_row_count);
    report.skipped = UniqueSkips(plan.skipped);
    if (!plan.conflicts.empty()) {
        report.result = Result::conflict;
        report.conflicts = plan.conflicts;
        return report;
    }
    if (skip_row_count && plan.changes.empty() && plan.unchanged == 0) {
        report.result = Result::no_row_applied;
        return report;
    }
    if (plan.changes.empty()) {
        report.result = Result::ok;
        report.noop = true;
        return report;
    }
    if (skip_row_count) {
        std::vector<Observed> checked;
        for (const Observed& row : observed)
            if (row.rows == 1) checked.push_back(row);
        observed = std::move(checked);
    }
    std::string mode_before;
    if (!store.JournalMode(mode_before)) {
        report.result = Result::observe_failed;
        return report;
    }
    std::uint64_t free_bytes = 0;
    std::uint64_t database_bytes = 0;
    if (!store.ReadSpace(free_bytes, database_bytes) || !HasFreeSpace(free_bytes, database_bytes)) {
        report.result = Result::no_space;
        return report;
    }
    if (!store.Snapshot(report.snapshot)) {
        report.result = Result::snapshot_failed;
        return report;
    }
    const BatchJournal journal{input.database, report.snapshot, input.operation, plan.changes,
                               store.Identity()};
    if (!store.WriteJournal(journal)) {
        report.result = Result::journal_failed;
        return report;
    }
    report.result = Transact(store, observed, plan.changes);
    if (report.result != Result::ok) return report;
    report.changes = plan.changes;
    if (!store.UpdateOwned(plan.changes, false)) {
        report.result = Result::ledger_failed;
        return report;
    }
    std::string mode_after;
    if (!store.JournalMode(mode_after)) report.result = Result::verify_failed;
    else if (mode_after != mode_before) report.result = Result::journal_mode_changed;
    return report;
}

inline BatchReport RestoreOperation(Store& store, const BatchJournal& journal) {
    BatchReport report;
    report.operation = journal.operation;
    if (!store.AcquireLock(kLockTimeoutMs)) {
        report.result = Result::lock_timeout;
        return report;
    }
    detail::LockGuard guard(store);
    if (!journal.identity.empty() && store.Identity() != journal.identity) {
        report.result = Result::database_replaced;
        return report;
    }
    std::vector<Observed> observed = detail::Identities(journal.changes);
    if (!detail::ObserveRows(store, observed)) {
        report.result = Result::observe_failed;
        return report;
    }
    const PlanResult plan = PlanRestore(journal, observed);
    if (!plan.conflicts.empty()) {
        report.result = Result::conflict;
        report.conflicts = plan.conflicts;
        return report;
    }
    // A row already back at its old value is no longer the filter's, so the restore drops it too.
    if (plan.changes.empty()) {
        report.result = store.UpdateOwned(journal.changes, true) ? Result::ok : Result::ledger_failed;
        report.noop = true;
        return report;
    }
    if (!store.Snapshot(report.snapshot)) {
        report.result = Result::snapshot_failed;
        return report;
    }
    report.result = Transact(store, observed, plan.changes);
    report.changes = plan.changes;
    if (report.result == Result::ok && !store.UpdateOwned(journal.changes, true))
        report.result = Result::ledger_failed;
    return report;
}

struct Entry {
    std::string name;
    std::int64_t epoch = 0;
};

// Names beyond the newest `keep` entries. Snapshots and logs share this bound.
inline std::vector<std::string> ExpiredNames(std::vector<Entry> entries, std::size_t keep) {
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.epoch > b.epoch; });
    std::vector<std::string> expired;
    for (std::size_t i = keep; i < entries.size(); ++i) expired.push_back(entries[i].name);
    return expired;
}

struct Status {
    std::string active_user;
    std::uint64_t desired_generation = 0;
    std::uint64_t applied_generation = 0;
    std::uint64_t cache_age_seconds = 0;
    std::string last_error = "none";
    bool restore_available = false;
    std::vector<ConflictRow> conflicts;
};

inline const char* ConflictName(Conflict conflict) {
    switch (conflict) {
    case Conflict::row_count: return "row_count";
    case Conflict::invalid_value: return "invalid_value";
    case Conflict::invalid_target: return "invalid_target";
    case Conflict::persistent_rewrite: return "persistent_rewrite";
    }
    return "unknown";
}

inline std::string SerializeStatus(const Status& status) {
    std::string text = "active_user=" + status.active_user + "\n" +
           "desired_generation=" + std::to_string(status.desired_generation) + "\n" +
           "applied_generation=" + std::to_string(status.applied_generation) + "\n" +
           "cache_age_seconds=" + std::to_string(status.cache_age_seconds) + "\n" +
           "last_error=" + status.last_error + "\n" +
           "restore_available=" + (status.restore_available ? "yes" : "no") + "\n";
    for (const ConflictRow& row : status.conflicts)
        text += "conflict=" + row.suffix + "|" + row.title_id + "|" + ConflictName(row.conflict) + "\n";
    return text;
}

struct OnceReport {
    bool cached = false;
    VisibilityMatrix::Error error = VisibilityMatrix::Error::none;
    std::uint64_t generation = 0;
    BatchReport batch;
    // Issue #256: the plan rows hidden with the reason "unlisted", over every listed user.
    std::size_t unlisted_hidden = 0;
};

// A protected app enters the batch only with protected_follow on and a row that follows the matrix
// (issue #255).
inline std::vector<Desired> DesiredFromPlans(const std::vector<VisibilityPlan::UserPlan>& plans,
                                             bool protected_follow = false) {
    std::vector<Desired> desired;
    for (const VisibilityPlan::UserPlan& plan : plans) {
        if (plan.baseline) continue;
        for (const VisibilityPlan::PlanRow& row : plan.rows) {
            if (row.action == VisibilityPlan::Action::untouched) continue;
            if (VisibilityPlan::IsProtected(row.title_id) &&
                (!protected_follow || row.reason == VisibilityPlan::kProtectedReason))
                continue;
            desired.push_back({plan.user_id, row.title_id,
                               row.action == VisibilityPlan::Action::visible ? VW::kVisible : VW::kHidden});
        }
    }
    return desired;
}

// Validates and caches the export, then plans and applies it in one batch. Nothing runs when the
// switch is off or the export is rejected.
inline OnceReport ApplyOnce(Store& store, std::string_view csv, const VisibilityMatrix::Matrix* active,
                            const VisibilityPlan::Mapping& mapping,
                            const std::vector<std::string>& console_users, const std::string& database,
                            const std::string& operation, bool enabled, Gate* gate = nullptr,
                            const std::vector<std::string>& unlisted_users = {},
                            bool protected_follow = false, bool skip_row_count = false) {
    OnceReport report;
    if (!enabled) {
        report.batch.result = Result::disabled;
        return report;
    }
    const VisibilityMatrix::Activation activation = VisibilityMatrix::Activate(csv, active);
    if (!activation.ok) {
        report.error = activation.error;
        return report;
    }
    if (!store.WriteCache(std::string(csv))) {
        report.batch.result = Result::cache_failed;
        return report;
    }
    report.cached = true;
    report.generation = activation.matrix.revision;
    std::vector<VisibilityPlan::UserPlan> plans =
        VisibilityPlan::Plan(mapping, activation.matrix, console_users, protected_follow);
    if (!unlisted_users.empty()) {
        VisibilityPlan::UnlistedTitles titles;
        for (const std::string& user : unlisted_users) {
            if (!store.ListTitles(user, titles[user])) {
                report.batch.result = Result::observe_failed;
                return report;
            }
        }
        // HideUnlisted never touches a protected app, so with protected_follow on a protected app keeps
        // its sheet row and is never "unlisted" (issues #255 and #256).
        VisibilityPlan::HideUnlisted(plans, mapping, titles);
        for (const VisibilityPlan::UserPlan& plan : plans)
            for (const VisibilityPlan::PlanRow& row : plan.rows)
                if (row.reason == VisibilityPlan::kUnlistedReason) ++report.unlisted_hidden;
    }
    std::vector<Desired> desired = DesiredFromPlans(plans, protected_follow);
    if (gate != nullptr) gate->Activated(activation.matrix.revision);
    if (gate != nullptr) desired = gate->Admit(desired);
    std::vector<std::string> users;
    for (const VisibilityPlan::UserPlan& plan : plans) users.push_back(plan.user_id);
    report.batch =
        ApplyBatch(store, BatchInput{database, operation, desired}, protected_follow, users, skip_row_count);
    if (gate != nullptr) gate->Record(report.batch);
    return report;
}

} // namespace Eden::VisibilityApply
