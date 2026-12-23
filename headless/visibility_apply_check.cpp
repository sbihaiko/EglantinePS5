// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of apply-once for the full matrix (visibility_apply.h, spec #195, issue #211). No console
// is needed: the store is a fake that records every call in order.
#include "visibility_apply.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace Eden::VisibilityApply;
namespace VM = Eden::VisibilityMatrix;
namespace VP = Eden::VisibilityPlan;

namespace {

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

std::string Join(const std::vector<std::string>& items) {
    std::string joined;
    for (const std::string& item : items) {
        if (!joined.empty()) joined += ",";
        joined += item;
    }
    return joined;
}

constexpr const char* kDatabase = "/system_data/priv/mms/app.db";
constexpr const char* kTitle = "PPSA99200";
constexpr std::uint64_t kMiB = 1024 * 1024;

Desired Want(int visible) { return Desired{"1", kTitle, visible}; }

Observed Seen(int rows, int visible, bool owned) {
    Observed observed;
    observed.suffix = "1";
    observed.title_id = kTitle;
    observed.rows = rows;
    observed.visible = visible;
    observed.owned = owned;
    return observed;
}

class FakeStore final : public Store {
public:
    bool lock_ok = true;
    bool sentinel = false;
    std::uint64_t free_bytes = 10 * kMiB;
    std::uint64_t database_bytes = 1024;
    std::string mode_before = "delete";
    std::string mode_after = "delete";
    bool snapshot_ok = true;
    bool journal_ok = true;
    bool cache_ok = true;
    bool commit_applies = true;
    bool race_on_begin = false;
    int race_rows = 1;
    int race_visible = 1;

    Observed row = Seen(1, 1, false);
    // Issue #251: with ownership on, Observe reads owned from the ledger, and UpdateOwned keeps it.
    bool ownership = false;
    bool owned_ok = true;
    OwnedRows owned_rows;
    std::vector<std::string> calls;
    BatchJournal journal;
    std::string cache;

    bool AcquireLock(int timeout_ms) override {
        calls.push_back("lock:" + std::to_string(timeout_ms));
        return lock_ok;
    }
    void ReleaseLock() override { calls.push_back("unlock"); }
    bool SentinelPresent() override {
        calls.push_back("sentinel");
        return sentinel;
    }
    bool ReadSpace(std::uint64_t& free, std::uint64_t& database) override {
        calls.push_back("space");
        free = free_bytes;
        database = database_bytes;
        return true;
    }
    bool JournalMode(std::string& mode) override {
        calls.push_back("mode");
        mode = mode_reads_++ == 0 ? mode_before : mode_after;
        return true;
    }
    bool Observe(const std::string& suffix, const std::string& title_id, Observed& observed) override {
        calls.push_back("observe");
        observed = row;
        if (ownership) observed.owned = IsOwned(owned_rows, suffix, title_id, row.rows, row.visible);
        return true;
    }
    // Issue #256: the title rows of each user table, for EDEN_VISIBILITY_UNLISTED_HIDDEN.
    std::vector<std::string> titles;
    bool list_ok = true;
    bool ListTitles(const std::string& suffix, std::vector<std::string>& listed) override {
        calls.push_back("list:" + suffix);
        listed = titles;
        return list_ok;
    }
    bool UpdateOwned(const std::vector<Change>& changes, bool restore) override {
        if (!ownership) return true;
        calls.push_back("owned");
        if (owned_ok) RecordOwned(owned_rows, changes, restore);
        return owned_ok;
    }
    bool WriteCache(const std::string& csv) override {
        calls.push_back("cache");
        cache = csv;
        return cache_ok;
    }
    bool Snapshot(std::string& snapshot_path) override {
        calls.push_back("snapshot");
        snapshot_path = "/out/batch-snapshot.db";
        return snapshot_ok;
    }
    bool WriteJournal(const BatchJournal& written) override {
        calls.push_back("journal");
        journal = written;
        return journal_ok;
    }
    bool Begin() override {
        calls.push_back("begin");
        pending_ = false;
        if (race_on_begin) {
            row.rows = race_rows;
            row.visible = race_visible;
        }
        return true;
    }
    bool UpdateVisible(const Change& change, int& changed) override {
        calls.push_back("update");
        changed = row.rows == 1 && row.visible == change.from ? 1 : 0;
        pending_ = changed == 1;
        pending_to_ = change.to;
        return true;
    }
    bool Commit() override {
        calls.push_back("commit");
        if (pending_ && commit_applies) row.visible = pending_to_;
        pending_ = false;
        return true;
    }
    void Rollback() override {
        calls.push_back("rollback");
        pending_ = false;
    }

private:
    int mode_reads_ = 0;
    bool pending_ = false;
    int pending_to_ = 0;
};

void CheckBatchJournal() {
    BatchJournal journal;
    journal.database = kDatabase;
    journal.snapshot = "/data/eglantineps5/tile-filter/batch-snapshot-100.db";
    journal.operation = "op-100";
    journal.changes = {{"1", "PPSA99200", 1, 0}, {"1", "PPSA99201", 1, 0}};
    const std::string expected =
        "eglantineps5-tile-filter-batch 1\n"
        "database=/system_data/priv/mms/app.db\n"
        "snapshot=/data/eglantineps5/tile-filter/batch-snapshot-100.db\n"
        "operation=op-100\n"
        "change=1|PPSA99200|1|0\n"
        "change=1|PPSA99201|1|0\n"
        "end\n";
    Expect(SerializeBatch(journal) == expected,
           "the batch journal lists each change with its old and new value");

    BatchJournal parsed;
    Expect(ParseBatch(expected, parsed) && parsed.operation == "op-100" &&
               parsed.changes.size() == 2 && parsed.changes[1].title_id == "PPSA99201" &&
               parsed.changes[1].from == 1 && parsed.changes[1].to == 0,
           "a batch journal parses back to the same changes");
    Expect(!ParseBatch(expected.substr(0, expected.size() - 4), parsed),
           "a torn batch journal without the end line is refused");
    Expect(!ParseBatch("eglantineps5-tile-filter-batch 1\ndatabase=/x\nsnapshot=/y\n"
                       "operation=op\nchange=1|PPSA98515|1|0\nend\n",
                       parsed),
           "a batch journal that names the protected app is refused");
    Expect(!ParseBatch("eglantineps5-tile-filter-batch 1\ndatabase=/x\nsnapshot=/y\n"
                       "operation=op\nchange=1|PPSA99200|2|0\nend\n",
                       parsed),
           "a batch journal with a value other than 0 or 1 is refused");
}

void CheckConflictPlanner() {
    const PlanResult same = PlanChanges({Want(1)}, {Seen(1, 1, false)});
    Expect(same.changes.empty() && same.conflicts.empty(), "an unchanged row plans no change");

    const PlanResult hide = PlanChanges({Want(0)}, {Seen(1, 1, false)});
    Expect(hide.changes.size() == 1 && hide.changes[0].from == 1 && hide.changes[0].to == 0,
           "a visible row the matrix hides plans visible = 0");

    const PlanResult keep = PlanChanges({Want(1)}, {Seen(1, 0, false)});
    Expect(keep.changes.empty() && keep.conflicts.empty(),
           "a row hidden before the filter stays hidden");

    const PlanResult show = PlanChanges({Want(1)}, {Seen(1, 0, true)});
    Expect(show.changes.size() == 1 && show.changes[0].from == 0 && show.changes[0].to == 1,
           "a row this filter hid becomes visible again");

    const PlanResult missing = PlanChanges({Want(1)}, {Seen(0, -1, false)});
    Expect(missing.conflicts.size() == 1 && missing.conflicts[0].conflict == Conflict::row_count,
           "a missing row is a conflict and plans no change");

    const PlanResult duplicate = PlanChanges({Want(0)}, {Seen(2, 1, false)});
    Expect(duplicate.conflicts.size() == 1 && duplicate.changes.empty() &&
               duplicate.conflicts[0].conflict == Conflict::row_count,
           "a duplicate row is a conflict and plans no change");

    const PlanResult bad_value = PlanChanges({Want(0)}, {Seen(1, 2, false)});
    Expect(bad_value.conflicts.size() == 1 && bad_value.conflicts[0].conflict == Conflict::invalid_value,
           "a before-value other than 0 or 1 is a conflict");

    const PlanResult bad_suffix =
        PlanChanges({Desired{"1; DROP TABLE x", kTitle, 0}}, {Seen(1, 1, false)});
    Expect(bad_suffix.conflicts.size() == 1 &&
               bad_suffix.conflicts[0].conflict == Conflict::invalid_target,
           "a target that fails the identifier check is a conflict");

    const PlanResult protected_title =
        PlanChanges({Desired{"1", "PPSA98515", 0}}, {Seen(1, 1, false)});
    Expect(protected_title.conflicts.size() == 1 &&
               protected_title.conflicts[0].conflict == Conflict::invalid_target,
           "the protected app is never a planned target");
}

void CheckRestorePlanner() {
    BatchJournal journal;
    journal.changes = {{"1", kTitle, 1, 0}};

    const PlanResult restored = PlanRestore(journal, {Seen(1, 0, true)});
    Expect(restored.changes.size() == 1 && restored.changes[0].from == 0 &&
               restored.changes[0].to == 1 && restored.conflicts.empty(),
           "restore sets the journaled old value back");

    const PlanResult done = PlanRestore(journal, {Seen(1, 1, false)});
    Expect(done.changes.empty() && done.conflicts.empty(),
           "a row already at the old value causes no write");

    const PlanResult neither = PlanRestore(journal, {Seen(1, 2, false)});
    Expect(neither.conflicts.size() == 1 && neither.conflicts[0].conflict == Conflict::invalid_value,
           "a row that holds neither value is a conflict and is not written");

    const PlanResult missing = PlanRestore(journal, {Seen(0, -1, false)});
    Expect(missing.conflicts.size() == 1 && missing.conflicts[0].conflict == Conflict::row_count,
           "a missing row is a conflict on restore");

    const PlanResult untouched = PlanRestore(BatchJournal{}, {});
    Expect(untouched.changes.empty() && untouched.conflicts.empty(),
           "a row hidden before the batch is not in the journal and gets no restore");
}

void CheckBatchOrder() {
    FakeStore store;
    const BatchReport report = ApplyBatch(store, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(report.result == Result::ok && !report.noop && report.changes.size() == 1,
           "a visible row the matrix hides is written and verified");
    Expect(store.row.visible == 0, "the live row holds 0 after commit");
    Expect(store.journal.operation == "op-100" && store.journal.changes.size() == 1 &&
               store.journal.changes[0].from == 1 && store.journal.changes[0].to == 0,
           "the recovery record holds the old value before the transaction");
    Expect(Join(store.calls) ==
               "sentinel,lock:3000,observe,mode,space,snapshot,journal,begin,observe,update,"
               "commit,observe,mode,unlock",
           "the batch runs sentinel, lock, snapshot, journal, transaction, verify, then unlock");
}

void CheckBatchNoop() {
    FakeStore store;
    const BatchReport report = ApplyBatch(store, BatchInput{kDatabase, "op-100", {Want(1)}});
    Expect(report.result == Result::ok && report.noop,
           "a matrix that already holds causes no write");
    Expect(Join(store.calls) == "sentinel,lock:3000,observe,unlock",
           "a no-op reconciliation takes no snapshot and writes nothing");
}

void CheckBatchGuards() {
    FakeStore sentinel;
    sentinel.sentinel = true;
    const BatchReport stopped = ApplyBatch(sentinel, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(stopped.result == Result::stopped_by_sentinel && Join(sentinel.calls) == "sentinel",
           "the sentinel stops the batch before the lock and any read");

    FakeStore locked;
    locked.lock_ok = false;
    const BatchReport timed_out = ApplyBatch(locked, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(timed_out.result == Result::lock_timeout &&
               Join(locked.calls) == "sentinel,lock:3000",
           "a write lock that times out stops the batch before any read");

    FakeStore conflict;
    conflict.row = Seen(2, 1, false);
    const BatchReport conflicted = ApplyBatch(conflict, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(conflicted.result == Result::conflict && !conflicted.conflicts.empty() &&
               Join(conflict.calls) == "sentinel,lock:3000,observe,unlock",
           "a conflict stops the batch before the snapshot");

    FakeStore full;
    full.free_bytes = kMiB;
    const BatchReport no_space = ApplyBatch(full, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(no_space.result == Result::no_space &&
               Join(full.calls) == "sentinel,lock:3000,observe,mode,space,unlock",
           "a batch without free space for a copy takes no snapshot");

    FakeStore snapshot;
    snapshot.snapshot_ok = false;
    const BatchReport no_snapshot = ApplyBatch(snapshot, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(no_snapshot.result == Result::snapshot_failed && snapshot.row.visible == 1 &&
               Join(snapshot.calls).find("journal") == std::string::npos,
           "a failed snapshot writes no recovery record and no row");
}

void CheckRevalidation() {
    FakeStore before_value;
    before_value.race_on_begin = true;
    before_value.race_visible = 0;
    const BatchReport changed = ApplyBatch(before_value, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(changed.result == Result::revalidate_failed,
           "a before-value changed by another writer aborts the batch");
    Expect(Join(before_value.calls).find("update") == std::string::npos &&
               Join(before_value.calls).find("commit") == std::string::npos,
           "the revalidation failure writes no row and commits nothing");

    FakeStore cardinality;
    cardinality.race_on_begin = true;
    cardinality.race_rows = 2;
    const BatchReport rows = ApplyBatch(cardinality, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(rows.result == Result::revalidate_failed,
           "a row count changed by another writer aborts the batch");
}

void CheckPostCommit() {
    FakeStore lost;
    lost.commit_applies = false;
    const BatchReport mismatch = ApplyBatch(lost, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(mismatch.result == Result::verify_failed,
           "a row that does not hold the new value after commit aborts the batch");

    FakeStore mode;
    mode.mode_after = "wal";
    const BatchReport changed_mode = ApplyBatch(mode, BatchInput{kDatabase, "op-100", {Want(0)}});
    Expect(changed_mode.result == Result::journal_mode_changed,
           "a journal mode that changes during the batch aborts it");
}

void CheckRestoreOperation() {
    FakeStore store;
    store.row = Seen(1, 0, true);
    BatchJournal journal;
    journal.database = kDatabase;
    journal.snapshot = "/out/batch-snapshot.db";
    journal.operation = "op-100";
    journal.changes = {{"1", kTitle, 1, 0}};
    const BatchReport report = RestoreOperation(store, journal);
    Expect(report.result == Result::ok && store.row.visible == 1,
           "restore op-100 sets the journaled old value back");
}

void CheckRetention() {
    std::vector<Entry> entries;
    for (std::int64_t i = 1; i <= 10; ++i)
        entries.push_back({"snap-" + std::to_string(i), i * 100});
    const std::vector<std::string> expired = ExpiredNames(entries, kKeepSnapshots);
    Expect(expired == std::vector<std::string>({"snap-2", "snap-1"}),
           "the two oldest snapshots expire when eight are kept");
    Expect(ExpiredNames(entries, 20).empty(), "no entry expires while the count is within the limit");
}

void CheckFreeSpace() {
    Expect(HasFreeSpace(10 * kMiB, 1024), "a 10 MiB volume has room for a copy of a small database");
    Expect(!HasFreeSpace(kMiB, 1024), "a volume with only the margin has no room for a copy");
    Expect(!HasFreeSpace(3 * kMiB, 2 * kMiB), "two copies of a 2 MiB database do not fit in 3 MiB");
    Expect(HasFreeSpace(3 * kMiB, kMiB), "two copies of a 1 MiB database fit in 3 MiB");
}

void CheckStatus() {
    Status status;
    status.active_user = "1";
    status.desired_generation = 7;
    status.applied_generation = 6;
    status.cache_age_seconds = 120;
    status.last_error = "verify_failed";
    status.restore_available = true;
    Expect(SerializeStatus(status) ==
               "active_user=1\ndesired_generation=7\napplied_generation=6\n"
               "cache_age_seconds=120\nlast_error=verify_failed\nrestore_available=yes\n",
           "the status record lists the user, both generations, cache age, error and restore");
}

void CheckApplyOnce() {
    VP::Mapping mapping;
    mapping.tiles.push_back(VP::TileRow{kTitle, VP::Status::mapped, "g1", false, false});
    const std::string csv = "schema_version,revision,game_key,system_or_core,user:1\n1,1,g1,genesis,0\n";

    FakeStore off;
    const OnceReport disabled =
        ApplyOnce(off, csv, nullptr, mapping, {"1", "2"}, kDatabase, "op-100", false);
    Expect(disabled.batch.result == Result::disabled && !disabled.cached && off.calls.empty(),
           "with the switch off, apply-once reads, caches and writes nothing");

    FakeStore invalid;
    const OnceReport rejected = ApplyOnce(invalid, "<html>Sign in</html>", nullptr, mapping,
                                          {"1", "2"}, kDatabase, "op-100", true);
    Expect(rejected.error != VM::Error::none && !rejected.cached && invalid.calls.empty(),
           "an invalid export is rejected before the cache and the batch");

    FakeStore valid;
    const OnceReport applied =
        ApplyOnce(valid, csv, nullptr, mapping, {"1", "2"}, kDatabase, "op-100", true);
    Expect(applied.cached && applied.generation == VM::Parse(csv).matrix.revision && valid.cache == csv &&
               applied.batch.result == Result::ok && valid.row.visible == 0,
           "apply-once caches the validated matrix and hides the tile for the managed user");
    Expect(Join(valid.calls) ==
               "cache,sentinel,lock:3000,observe,mode,space,snapshot,journal,begin,observe,"
               "update,commit,observe,mode,unlock",
           "apply-once caches before the batch and skips the console user outside the matrix");

    // #247: a changed document with the same revision column is accepted and applied.
    const VM::Matrix active = VM::Parse(csv).matrix;
    const std::string edited =
        "schema_version,revision,game_key,system_or_core,user:1\n1,1,g1,genesis,1\n";
    FakeStore hidden;
    hidden.row = Seen(1, 0, true);
    const OnceReport edit =
        ApplyOnce(hidden, edited, &active, mapping, {"1"}, kDatabase, "op-101", true);
    Expect(edit.error == VM::Error::none && edit.cached && hidden.cache == edited &&
               edit.generation != applied.generation,
           "a changed document with the same revision column is cached with a new revision");

    // An unchanged document, with only the revision column raised, writes no row and no snapshot.
    const std::string bumped =
        "schema_version,revision,game_key,system_or_core,user:1\n1,7,g1,genesis,0\n";
    FakeStore steady;
    steady.row = Seen(1, 0, true);
    const OnceReport same =
        ApplyOnce(steady, bumped, &active, mapping, {"1"}, kDatabase, "op-102", true);
    Expect(same.error == VM::Error::none && same.generation == applied.generation &&
               same.batch.noop && same.batch.snapshot.empty(),
           "an unchanged document keeps the revision and takes no snapshot");
}

// The matrix pads user 1 to the 10-digit table suffix (issue #245); a direct batch keeps "1".
bool HoldsRow(const OwnedRows& rows) {
    return rows.count(OwnedKey("1", kTitle)) == 1 || rows.count(OwnedKey("0000000001", kTitle)) == 1;
}

void CheckOwnedLedgerFile() {
    OwnedRows rows;
    rows.insert(OwnedKey("2", "PPSA99201"));
    rows.insert(OwnedKey("1", kTitle));
    const std::string text = SerializeOwned(rows);
    Expect(text == "eglantineps5-tile-filter-owned 1\n1|PPSA99200\n2|PPSA99201\nend\n",
           "the ownership ledger lists one sorted suffix|title_id row per line");
    OwnedRows parsed;
    Expect(ParseOwned(text, parsed) && parsed == rows, "the ownership ledger parses back to the same rows");
    Expect(ParseOwned("eglantineps5-tile-filter-owned 1\nend\n", parsed) && parsed.empty(),
           "an empty ownership ledger parses to no rows");

    OwnedRows corrupt;
    corrupt.insert(OwnedKey("1", kTitle));
    Expect(!ParseOwned("garbage\n", corrupt) && corrupt.empty(),
           "a corrupt ownership ledger is refused and counts as empty");
    Expect(!ParseOwned(text.substr(0, text.size() - 4), corrupt) && corrupt.empty(),
           "a torn ownership ledger without the end line is refused");
    Expect(!ParseOwned("eglantineps5-tile-filter-owned 1\n1|PPSA98515\nend\n", corrupt),
           "an ownership ledger that names the protected app is refused");
    Expect(!ParseOwned("eglantineps5-tile-filter-owned 1\n1;x|PPSA99200\nend\n", corrupt),
           "an ownership ledger with a bad suffix is refused");

    Expect(IsOwned(rows, "1", kTitle, 1, 0), "a ledger row that is hidden now is owned");
    Expect(!IsOwned(rows, "1", kTitle, 1, 1), "a ledger row that is visible now is not owned");
    Expect(!IsOwned(rows, "1", "PPSA99202", 1, 0), "a hidden row outside the ledger is not owned");
    Expect(!IsOwned(rows, "1", kTitle, 2, 0), "a duplicate row is not owned");
}

void CheckOwnershipHideThenShow() {
    VP::Mapping mapping;
    mapping.tiles.push_back(VP::TileRow{kTitle, VP::Status::mapped, "g1", false, false});
    const std::string hide = "schema_version,revision,game_key,system_or_core,user:1\n1,1,g1,genesis,0\n";
    const std::string show = "schema_version,revision,game_key,system_or_core,user:1\n1,2,g1,genesis,1\n";

    FakeStore store;
    store.ownership = true;
    const OnceReport first = ApplyOnce(store, hide, nullptr, mapping, {"1"}, kDatabase, "op-1", true);
    Expect(first.batch.result == Result::ok && store.row.visible == 0 && HoldsRow(store.owned_rows),
           "a committed batch adds the row it hid to the ownership ledger");
    Expect(Join(store.calls).find("commit,observe,owned,mode") != std::string::npos,
           "the ledger is written after the verify and before the batch returns");

    const VM::Matrix active = VM::Parse(hide).matrix;
    store.calls.clear();
    const OnceReport second = ApplyOnce(store, show, &active, mapping, {"1"}, kDatabase, "op-2", true);
    Expect(second.batch.result == Result::ok && second.batch.changes.size() == 1 &&
               second.batch.changes[0].from == 0 && second.batch.changes[0].to == 1 &&
               store.row.visible == 1,
           "a matrix that shows an owned row sets it visible again");
    Expect(store.journal.operation == "op-2" && store.journal.changes.size() == 1 &&
               store.journal.changes[0].to == 1,
           "the show is journaled like any change");
    Expect(!HoldsRow(store.owned_rows), "a shown row leaves the ownership ledger");
}

void CheckOwnershipForeignRow() {
    FakeStore store;
    store.ownership = true;
    store.row = Seen(1, 0, false);
    const BatchReport report = ApplyBatch(store, BatchInput{kDatabase, "op-1", {Want(1)}});
    Expect(report.result == Result::ok && report.noop && store.row.visible == 0,
           "a row hidden by another writer stays hidden when the matrix shows it");
    Expect(store.owned_rows.empty(), "a foreign hidden row never enters the ownership ledger");

    FakeStore off;
    off.row = Seen(1, 0, false);
    off.owned_rows.insert(OwnedKey("1", kTitle));
    const BatchReport hide_only = ApplyBatch(off, BatchInput{kDatabase, "op-1", {Want(1)}});
    Expect(hide_only.noop && off.row.visible == 0, "with ownership off the batch only hides");
}

void CheckOwnershipRestore() {
    FakeStore store;
    store.ownership = true;
    ApplyBatch(store, BatchInput{kDatabase, "op-1", {Want(0)}});
    Expect(HoldsRow(store.owned_rows), "the hidden row is owned before the restore");
    const BatchJournal journal = store.journal;
    const BatchReport report = RestoreOperation(store, journal);
    Expect(report.result == Result::ok && store.row.visible == 1 && store.owned_rows.empty(),
           "restore drops the row it sets back from the ownership ledger");

    FakeStore noop;
    noop.ownership = true;
    noop.owned_rows.insert(OwnedKey("1", kTitle));
    const BatchReport already = RestoreOperation(noop, journal);
    Expect(already.result == Result::ok && already.noop && noop.owned_rows.empty(),
           "a restore that finds the old value already in place also drops the row");
}

void CheckOwnershipWriteFailure() {
    FakeStore store;
    store.ownership = true;
    store.owned_ok = false;
    const BatchReport report = ApplyBatch(store, BatchInput{kDatabase, "op-1", {Want(0)}});
    Expect(report.result == Result::ledger_failed && report.changes.size() == 1 && store.row.visible == 0,
           "a failed ledger write reports ledger_failed after the committed change");
}

// Issue #256: a listed user hides a game tile with no sheet row; the hide enters the ownership ledger,
// so a later sheet row that shows the game shows it again.
void CheckUnlistedLaterRow() {
    const std::string first = "schema_version,revision,game_key,system_or_core,user:1\n1,1,g0,genesis,1\n";
    const std::string later =
        "schema_version,revision,game_key,system_or_core,user:1\n1,2,g0,genesis,1\n1,2,g1,genesis,1\n";
    VP::Mapping unmapped;
    FakeStore store;
    store.ownership = true;
    store.titles = {kTitle, "NPXS40075"};
    const OnceReport hide = ApplyOnce(store, first, nullptr, unmapped, {"1"}, kDatabase, "op-1", true,
                                      nullptr, {"0000000001"});
    Expect(hide.batch.result == Result::ok && store.row.visible == 0 && HoldsRow(store.owned_rows) &&
               hide.unlisted_hidden == 1,
           "a listed user hides a game tile with no sheet row and owns the hide");
    Expect(Join(store.calls).find("cache,list:0000000001,sentinel") != std::string::npos,
           "the user table is listed before the batch takes the lock");

    VP::Mapping mapped;
    mapped.tiles.push_back(VP::TileRow{kTitle, VP::Status::mapped, "g1", false, false});
    const VM::Matrix active = VM::Parse(first).matrix;
    const OnceReport show = ApplyOnce(store, later, &active, mapped, {"1"}, kDatabase, "op-2", true,
                                      nullptr, {"0000000001"});
    Expect(show.batch.result == Result::ok && store.row.visible == 1 && !HoldsRow(store.owned_rows) &&
               show.unlisted_hidden == 0,
           "a later sheet row that shows the game shows the owned row again");

    FakeStore unlisted;
    unlisted.titles = {kTitle};
    const OnceReport plain = ApplyOnce(unlisted, first, nullptr, unmapped, {"1"}, kDatabase, "op-3", true);
    Expect(plain.batch.result == Result::ok && plain.batch.noop && unlisted.row.visible == 1 &&
               Join(unlisted.calls).find("list:") == std::string::npos,
           "without listed users the batch lists no table and hides nothing new");

    FakeStore broken;
    broken.list_ok = false;
    const OnceReport failed = ApplyOnce(broken, first, nullptr, unmapped, {"1"}, kDatabase, "op-4", true,
                                        nullptr, {"0000000001"});
    Expect(failed.batch.result == Result::observe_failed && broken.row.visible == 1,
           "a failed table listing stops the batch before any write");
}

// Issue #255: a store with one row per user, for the protected app follow and the all-users guard. The
// plan names each user by the canonical ID, so Add and Visible take the short ID of the matrix header.
constexpr const char* kProtected = "PPSA98515";

class UserStore final : public Store {
public:
    std::vector<Observed> rows;
    OwnedRows owned_rows;
    std::vector<std::string> observed_keys;

    void Add(const std::string& user, int visible, bool owned = false) {
        const std::string suffix = VM::CanonicalUserId(user);
        Observed row;
        row.suffix = suffix;
        row.title_id = kProtected;
        row.rows = 1;
        row.visible = visible;
        rows.push_back(row);
        if (owned) owned_rows.insert(OwnedKey(suffix, kProtected));
    }
    int Visible(const std::string& user) const {
        const std::string suffix = VM::CanonicalUserId(user);
        for (const Observed& row : rows)
            if (row.suffix == suffix) return row.visible;
        return -1;
    }
    // Issue #301: count rows of one title, with the given number of rows and visible value.
    void AddTitle(const std::string& suffix, const std::string& title, int count, int visible) {
        for (int i = 0; i < count; ++i) {
            Observed row;
            row.suffix = suffix;
            row.title_id = title;
            row.rows = 1;
            row.visible = visible;
            rows.push_back(row);
        }
    }
    std::vector<int> Values(const std::string& suffix, const std::string& title) const {
        std::vector<int> values;
        for (const Observed& row : rows)
            if (row.suffix == suffix && row.title_id == title) values.push_back(row.visible);
        return values;
    }

    bool AcquireLock(int) override { return true; }
    void ReleaseLock() override {}
    bool SentinelPresent() override { return false; }
    bool ReadSpace(std::uint64_t& free, std::uint64_t& database) override {
        free = 10 * kMiB;
        database = 1024;
        return true;
    }
    bool JournalMode(std::string& mode) override {
        mode = "delete";
        return true;
    }
    bool Observe(const std::string& suffix, const std::string& title_id, Observed& observed) override {
        observed_keys.push_back(OwnedKey(suffix, title_id));
        observed = Observed{};
        int matches = 0;
        for (const Observed& row : rows)
            if (row.suffix == suffix && row.title_id == title_id) {
                observed = row;
                ++matches;
            }
        observed.rows = matches;
        if (matches != 1) observed.visible = -1;
        observed.owned = IsOwned(owned_rows, suffix, title_id, observed.rows, observed.visible);
        return true;
    }
    bool WriteCache(const std::string&) override { return true; }
    bool Snapshot(std::string& path) override {
        path = "/out/snapshot.db";
        return true;
    }
    bool WriteJournal(const BatchJournal& written) override {
        journal = written;
        return true;
    }
    bool Begin() override {
        pending_.clear();
        return true;
    }
    bool UpdateVisible(const Change& change, int& changed) override {
        changed = 0;
        for (const Observed& row : rows)
            if (row.suffix == change.suffix && row.title_id == change.title_id && row.visible == change.from)
                changed = 1;
        if (changed == 1) pending_.push_back(change);
        return true;
    }
    bool Commit() override {
        for (const Change& change : pending_)
            for (Observed& row : rows)
                if (row.suffix == change.suffix && row.title_id == change.title_id) row.visible = change.to;
        pending_.clear();
        return true;
    }
    void Rollback() override { pending_.clear(); }
    bool UpdateOwned(const std::vector<Change>& changes, bool restore) override {
        RecordOwned(owned_rows, changes, restore);
        return true;
    }
    bool ListTitles(const std::string&, std::vector<std::string>& listed) override {
        listed = {kProtected};
        return true;
    }

    BatchJournal journal;

private:
    std::vector<Change> pending_;
};

VP::Mapping ProtectedMapping() {
    VP::Mapping mapping;
    mapping.tiles.push_back(VP::TileRow{kProtected, VP::Status::mapped, "eglantineps5", true, true});
    return mapping;
}

std::string ProtectedMatrix(int revision, const char* cells) {
    return "schema_version,revision,game_key,system_or_core,user:1,user:2,user:3\n1," +
           std::to_string(revision) + ",eglantineps5,ps5," + cells + "\n";
}

void CheckProtectedFollowOff() {
    VW::Target target;
    Expect(VW::ValidateTarget("1", kProtected, target) == VW::TargetError::protected_title &&
               VW::ValidateTarget("1", kProtected, target, true) == VW::TargetError::protected_title,
           "the single-tile write still refuses the protected app");
    Expect(VW::ValidateTarget("1", kProtected, target, true, true) == VW::TargetError::none,
           "the batch may name the protected app only when it asks for it");

    UserStore store;
    store.Add("1", 1);
    store.Add("2", 1);
    store.Add("3", 1);
    const OnceReport report = ApplyOnce(store, ProtectedMatrix(1, "1,0,0"), nullptr, ProtectedMapping(),
                                        {"1", "2", "3"}, kDatabase, "op-1", true);
    Expect(report.batch.result == Result::ok && report.batch.noop && store.Visible("2") == 1 &&
               store.observed_keys.empty(),
           "with the follow switch off the batch skips the protected app");
    Expect(PlanChanges({Desired{"2", kProtected, VW::kHidden}}, {store.rows[1]}).conflicts.size() == 1,
           "with the follow switch off the planner refuses the protected app");
}

void CheckProtectedFollowOn() {
    UserStore store;
    store.Add("1", 1);
    store.Add("2", 1);
    store.Add("3", 1);
    const OnceReport hide = ApplyOnce(store, ProtectedMatrix(1, "1,0,0"), nullptr, ProtectedMapping(),
                                      {"1", "2", "3"}, kDatabase, "op-1", true, nullptr, {}, true);
    Expect(hide.batch.result == Result::ok && hide.batch.changes.size() == 2 && store.Visible("1") == 1 &&
               store.Visible("2") == 0 && store.Visible("3") == 0,
           "with the follow switch on the protected app is hidden where the cell is 0");
    Expect(hide.batch.protected_refused.empty(), "a plan that keeps one user visible refuses nothing");
    Expect(store.owned_rows.count(OwnedKey(VM::CanonicalUserId("2"), kProtected)) == 1,
           "a hidden protected row enters the ownership ledger");

    const VM::Matrix active = VM::Parse(ProtectedMatrix(1, "1,0,0")).matrix;
    const OnceReport show = ApplyOnce(store, ProtectedMatrix(2, "1,1,0"), &active, ProtectedMapping(),
                                      {"1", "2", "3"}, kDatabase, "op-2", true, nullptr, {}, true);
    Expect(show.batch.result == Result::ok && store.Visible("2") == 1 && store.Visible("3") == 0,
           "an owned protected row shows again where the cell is 1");

    BatchJournal parsed;
    Expect(ParseBatch(SerializeBatch(store.journal), parsed, true) && parsed.changes.size() == 1 &&
               parsed.changes[0].title_id == kProtected,
           "with the follow switch on a batch record that names the protected app parses for a restore");
    Expect(!ParseBatch(SerializeBatch(store.journal), parsed),
           "with the follow switch off a batch record that names the protected app is refused");
    OwnedRows owned;
    Expect(ParseOwned("eglantineps5-tile-filter-owned 1\n1|PPSA98515\nend\n", owned, true) &&
               owned.size() == 1,
           "with the follow switch on the ownership ledger may hold the protected app");
}

void CheckProtectedAllUsersGuard() {
    UserStore store;
    store.Add("1", 1);
    store.Add("2", 1);
    store.Add("3", 1);
    const OnceReport report = ApplyOnce(store, ProtectedMatrix(1, "0,0,0"), nullptr, ProtectedMapping(),
                                        {"1", "2", "3"}, kDatabase, "op-1", true, nullptr, {}, true);
    Expect(report.batch.result == Result::ok && report.batch.noop && store.Visible("1") == 1 &&
               store.Visible("2") == 1 && store.Visible("3") == 1,
           "a plan that hides the protected app for every user hides it for none");
    Expect(report.batch.protected_refused.size() == 1 && report.batch.protected_refused[0] == kProtected,
           "the batch names the refused protected app");

    UserStore foreign;
    foreign.Add("1", 0);
    foreign.Add("2", 1);
    foreign.Add("3", 1);
    const OnceReport kept = ApplyOnce(foreign, ProtectedMatrix(1, "1,0,0"), nullptr, ProtectedMapping(),
                                      {"1", "2", "3"}, kDatabase, "op-1", true, nullptr, {}, true);
    Expect(kept.batch.noop && foreign.Visible("2") == 1 && kept.batch.protected_refused.size() == 1,
           "a foreign hidden row that the batch cannot show does not count as visible");

    UserStore baseline;
    baseline.Add("1", 1);
    baseline.Add("2", 1);
    baseline.Add("9", 1);
    const std::string two_users =
        "schema_version,revision,game_key,system_or_core,user:1,user:2\n1,1,eglantineps5,ps5,0,0\n";
    const OnceReport outside = ApplyOnce(baseline, two_users, nullptr, ProtectedMapping(), {"1", "2", "9"},
                                         kDatabase, "op-1", true, nullptr, {}, true);
    Expect(outside.batch.result == Result::ok && baseline.Visible("1") == 0 && baseline.Visible("2") == 0 &&
               baseline.Visible("9") == 1 && outside.batch.protected_refused.empty(),
           "a console user outside the batch who still sees the protected app lets the batch hide it");
}

// Issues #255 and #256 together: a listed user never gets the protected app as "unlisted". With the
// follow switch off the protected app stays untouched; on, its sheet row decides.
void CheckProtectedFollowWithUnlisted() {
    const std::vector<std::string> listed = {VM::CanonicalUserId("2"), VM::CanonicalUserId("3")};
    UserStore off;
    off.Add("1", 1);
    off.Add("2", 1);
    off.Add("3", 1);
    const OnceReport kept = ApplyOnce(off, ProtectedMatrix(1, "1,0,0"), nullptr, ProtectedMapping(),
                                      {"1", "2", "3"}, kDatabase, "op-1", true, nullptr, listed);
    Expect(kept.batch.result == Result::ok && kept.batch.noop && kept.unlisted_hidden == 0 &&
               off.Visible("2") == 1 && off.Visible("3") == 1,
           "with the follow switch off the unlisted switch leaves the protected app untouched");

    VP::Mapping unmapped;
    UserStore bare;
    bare.Add("1", 1);
    bare.Add("2", 1);
    const OnceReport none = ApplyOnce(bare, ProtectedMatrix(1, "1,0,0"), nullptr, unmapped, {"1", "2"},
                                      kDatabase, "op-1", true, nullptr, listed, true);
    Expect(none.batch.result == Result::ok && none.unlisted_hidden == 0 && bare.Visible("2") == 1,
           "a protected app with no sheet row is never unlisted with the follow switch on");

    UserStore on;
    on.Add("1", 1);
    on.Add("2", 1);
    on.Add("3", 1);
    const OnceReport follow = ApplyOnce(on, ProtectedMatrix(1, "1,0,0"), nullptr, ProtectedMapping(),
                                        {"1", "2", "3"}, kDatabase, "op-1", true, nullptr, listed, true);
    Expect(follow.batch.result == Result::ok && follow.unlisted_hidden == 0 && on.Visible("1") == 1 &&
               on.Visible("2") == 0 && on.Visible("3") == 0,
           "with both switches on the protected app follows its sheet row and is never unlisted");
}

// Issue #301: a title with no row, or with two rows, is skipped per title and never blocks the batch.
constexpr const char* kMissingTitle = "PPSA22728";
constexpr const char* kInstalledTitle = "CUSA05486";
constexpr const char* kDuplicateTitle = "PPSA13197";

Observed Titled(const std::string& suffix, const char* title, int rows, int visible) {
    Observed observed;
    observed.suffix = suffix;
    observed.title_id = title;
    observed.rows = rows;
    observed.visible = visible;
    return observed;
}

void CheckSkipRowCountPlanner() {
    const PlanResult mixed =
        PlanChanges({{"1", kMissingTitle, 0}, {"1", kInstalledTitle, 0}},
                    {Titled("1", kMissingTitle, 0, -1), Titled("1", kInstalledTitle, 1, 1)}, false, true);
    Expect(mixed.changes.size() == 1 && mixed.changes[0].title_id == kInstalledTitle &&
               mixed.changes[0].from == 1 && mixed.changes[0].to == 0,
           "a title with no row is skipped and the title with one row still changes");
    Expect(mixed.skipped.size() == 1 && mixed.skipped[0].title_id == kMissingTitle &&
               mixed.skipped[0].reason == "no_row" && mixed.conflicts.empty(),
           "the skipped title names its reason and the batch has no conflict");

    const PlanResult duplicate =
        PlanChanges({{"1", kDuplicateTitle, 0}, {"1", kInstalledTitle, 0}},
                    {Titled("1", kDuplicateTitle, 2, 1), Titled("1", kInstalledTitle, 1, 1)}, false, true);
    Expect(duplicate.changes.size() == 1 && duplicate.changes[0].title_id == kInstalledTitle &&
               duplicate.skipped.size() == 1 && duplicate.skipped[0].title_id == kDuplicateTitle &&
               duplicate.skipped[0].reason == "multiple_rows" && duplicate.conflicts.empty(),
           "a title with two rows is skipped and the other rows still change");

    const PlanResult off =
        PlanChanges({{"1", kMissingTitle, 0}, {"1", kInstalledTitle, 0}},
                    {Titled("1", kMissingTitle, 0, -1), Titled("1", kInstalledTitle, 1, 1)});
    Expect(off.changes.empty() && off.skipped.empty() && off.conflicts.size() == 1 &&
               off.conflicts[0].conflict == Conflict::row_count,
           "with the switch off a title with no row still refuses the whole batch");
}

void CheckSkipRowCountApply() {
    UserStore store;
    store.AddTitle("1", kMissingTitle, 0, 0);
    store.AddTitle("2", kMissingTitle, 0, 0);
    store.AddTitle("1", kInstalledTitle, 1, 1);
    store.AddTitle("2", kInstalledTitle, 1, 1);
    store.AddTitle("1", kDuplicateTitle, 2, 1);
    store.AddTitle("2", kDuplicateTitle, 2, 1);
    const std::vector<Desired> desired = {{"1", kMissingTitle, 1}, {"2", kMissingTitle, 1},
                                          {"1", kInstalledTitle, 0}, {"2", kInstalledTitle, 0},
                                          {"1", kDuplicateTitle, 0}, {"2", kDuplicateTitle, 0}};
    const BatchReport report = ApplyBatch(store, BatchInput{kDatabase, "op-skip", desired}, false, {}, true);
    Expect(report.result == Result::ok && !report.noop && report.changes.size() == 2,
           "a batch with a missing and a duplicate title applies the installed rows");
    Expect(store.Values("1", kInstalledTitle) == std::vector<int>{0} &&
               store.Values("2", kInstalledTitle) == std::vector<int>{0},
           "the installed title follows the catalog for every user");
    Expect(store.Values("1", kDuplicateTitle) == std::vector<int>{1, 1} &&
               store.Values("2", kDuplicateTitle) == std::vector<int>{1, 1} &&
               store.Values("1", kMissingTitle).empty(),
           "a skipped title never changes any row");
    Expect(report.skipped.size() == 2 && report.skipped[0].title_id == kMissingTitle &&
               report.skipped[1].title_id == kDuplicateTitle,
           "the report names each skipped title once with its reason");

    UserStore refused;
    refused.AddTitle("1", kMissingTitle, 0, 0);
    refused.AddTitle("1", kInstalledTitle, 1, 1);
    const BatchReport conflict =
        ApplyBatch(refused, BatchInput{kDatabase, "op-off", {{"1", kMissingTitle, 1}, {"1", kInstalledTitle, 0}}});
    Expect(conflict.result == Result::conflict && conflict.changes.empty() &&
               refused.Values("1", kInstalledTitle) == std::vector<int>{1},
           "with the switch off a missing row refuses the batch and writes nothing");

    UserStore none;
    none.AddTitle("1", kMissingTitle, 0, 0);
    const BatchReport nothing =
        ApplyBatch(none, BatchInput{kDatabase, "op-none", {{"1", kMissingTitle, 1}}}, false, {}, true);
    Expect(nothing.result == Result::no_row_applied && nothing.changes.empty(),
           "a batch that skips every title changes nothing and is not a good apply");

    UserStore confirmed;
    confirmed.AddTitle("1", kInstalledTitle, 1, 0);
    const BatchReport same =
        ApplyBatch(confirmed, BatchInput{kDatabase, "op-same", {{"1", kInstalledTitle, 0}}}, false, {}, true);
    Expect(same.result == Result::ok && same.noop && same.changes.empty(),
           "a row that already follows the catalog is a good apply with no change");
}

} // namespace

int main() {
    CheckUnlistedLaterRow();
    CheckBatchJournal();
    CheckConflictPlanner();
    CheckRestorePlanner();
    CheckBatchOrder();
    CheckBatchNoop();
    CheckBatchGuards();
    CheckRevalidation();
    CheckPostCommit();
    CheckRestoreOperation();
    CheckRetention();
    CheckFreeSpace();
    CheckStatus();
    CheckApplyOnce();
    CheckOwnedLedgerFile();
    CheckOwnershipHideThenShow();
    CheckOwnershipForeignRow();
    CheckOwnershipRestore();
    CheckOwnershipWriteFailure();
    CheckProtectedFollowOff();
    CheckProtectedFollowOn();
    CheckProtectedAllUsersGuard();
    CheckProtectedFollowWithUnlisted();
    CheckSkipRowCountPlanner();
    CheckSkipRowCountApply();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
