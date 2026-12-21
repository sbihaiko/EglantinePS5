// SPDX-License-Identifier: GPL-3.0-or-later
// Host drill of the single-tile write and restore (visibility_write.h, spec #195, issue #215, Spike 6).
// The store models app.db with fault injection: a transaction sees its own writes, a commit publishes
// them, and a killed process loses its open transaction. No console is needed.
#include "visibility_apply.h"
#include "visibility_matrix.h"
#include "visibility_write.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace Eden::VisibilityWrite;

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

constexpr const char* kTestTile = "PPSA99200";
constexpr const char* kOtherTile = "PPSA99201";
constexpr const char* kHiddenTile = "PPSA99202";

struct Row {
    std::string title_id;
    int visible;
};

class DrillStore final : public Store {
public:
    std::vector<Row> committed{{kTestTile, kVisible}, {kOtherTile, kVisible}, {kHiddenTile, kHidden}};
    std::vector<Row> working;
    bool in_transaction = false;
    bool journal_on_disk = false;
    bool retired = false;
    bool dead = false;
    bool reports_identity = true;
    std::string identity = "dev-1:ino-1";
    Journal journal;
    std::string fail_at;
    std::string die_after;
    std::vector<std::string> calls;

    bool Snapshot(std::string& snapshot_path) override {
        snapshot_path = "/out/visibility-write-snapshot.db";
        if (!Attempt("snapshot")) return false;
        Finish("snapshot");
        return true;
    }

    bool ReadRows(const Target& target, std::vector<int>& visible_values) override {
        if (!Attempt("read")) return false;
        const std::vector<Row>& view = in_transaction ? working : committed;
        visible_values.clear();
        for (const Row& row : view)
            if (row.title_id == target.title_id) visible_values.push_back(row.visible);
        return true;
    }

    bool WriteJournal(const Journal& written) override {
        if (!Attempt("journal")) return false;
        journal = written;
        journal_on_disk = true;
        Finish("journal");
        return true;
    }

    bool Begin() override {
        if (!Attempt("begin")) return false;
        working = committed;
        in_transaction = true;
        Finish("begin");
        return true;
    }

    bool UpdateVisible(const Target& target, int new_value, int expected_value, int& changed) override {
        changed = 0;
        if (!Attempt("update") || !in_transaction) return false;
        for (Row& row : working) {
            if (row.title_id == target.title_id && row.visible == expected_value) {
                row.visible = new_value;
                ++changed;
            }
        }
        Finish("update");
        return true;
    }

    bool Commit() override {
        if (!Attempt("commit") || !in_transaction) return false;
        committed = working;
        in_transaction = false;
        Finish("commit");
        return true;
    }

    void Rollback() override {
        calls.push_back("rollback");
        working = committed;
        in_transaction = false;
    }

    bool RetireJournal() override {
        if (!Attempt("retire")) return false;
        journal_on_disk = false;
        retired = true;
        Finish("retire");
        return true;
    }

    std::string Identity() override { return reports_identity ? identity : std::string(); }

    void ReplaceDatabase() {
        identity = "dev-1:ino-2";
        for (Row& row : committed)
            if (row.title_id == kTestTile) row.visible = kHidden;
        working = committed;
    }

    void Restart() {
        dead = false;
        fail_at.clear();
        die_after.clear();
        working = committed;
        in_transaction = false;
        calls.push_back("restart");
    }

private:
    bool Attempt(const char* step) {
        calls.push_back(step);
        return !dead && fail_at != step;
    }

    void Finish(const char* step) {
        if (die_after != step) return;
        dead = true;
        working = committed;
        in_transaction = false;
    }
};

Target TestTarget() {
    Target target;
    ValidateTarget("1", kTestTile, target);
    return target;
}

int Visible(const DrillStore& store, const char* title_id) {
    for (const Row& row : store.committed)
        if (row.title_id == title_id) return row.visible;
    return -1;
}

bool UnrelatedRowsSeeded(const DrillStore& store) {
    return store.committed.size() == 3 && Visible(store, kOtherTile) == kVisible &&
           Visible(store, kHiddenTile) == kHidden;
}

// The restart after a killed process: the restore an operator runs from the journal on disk.
void RecoverAfterKill(DrillStore& store) {
    store.Restart();
    if (store.journal_on_disk) RestoreFromJournal(store, store.journal);
}

void CheckKillPoints() {
    const char* const points[] = {"snapshot", "journal", "begin", "update", "commit"};
    for (const char* point : points) {
        DrillStore store;
        store.die_after = point;
        SingleTileWrite(store, "/db", TestTarget());
        RecoverAfterKill(store);
        const std::string label = std::string("killed after ") + point +
                                  " leaves the test tile visible and unrelated rows unchanged";
        Expect(Visible(store, kTestTile) == kVisible && UnrelatedRowsSeeded(store), label.c_str());
    }
}

void CheckRestoreKillPoints() {
    const char* const points[] = {"snapshot", "begin", "update", "commit", "retire"};
    for (const char* point : points) {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.die_after = point;
        RestoreFromJournal(store, store.journal);
        RecoverAfterKill(store);
        const std::string label = std::string("a restore killed after ") + point +
                                  " leaves the test tile visible after the second restore";
        Expect(Visible(store, kTestTile) == kVisible && UnrelatedRowsSeeded(store), label.c_str());
    }
}

void CheckPreexistingStates() {
    {
        DrillStore store;
        store.committed[0].visible = kHidden;
        const Report report = SingleTileWrite(store, "/db", TestTarget());
        Expect(report.result == Result::ok && report.noop && Join(store.calls) == "read" &&
                   !store.journal_on_disk && Visible(store, kTestTile) == kHidden,
               "a test tile hidden before the write gets no snapshot, no journal and no update");
    }
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.committed[0].visible = -1;
        store.working = store.committed;
        store.calls.clear();
        const Report report = RestoreFromJournal(store, store.journal);
        Expect(report.result == Result::precondition_failed && Join(store.calls) == "read" &&
                   Visible(store, kTestTile) == -1,
               "restore refuses a test tile that holds neither value and writes nothing");
    }
}

void CheckFailureInjection() {
    {
        DrillStore store;
        store.fail_at = "snapshot";
        const Report report = SingleTileWrite(store, "/db", TestTarget());
        Expect(report.result == Result::snapshot_failed && !store.journal_on_disk &&
                   Join(store.calls) == "read,snapshot" && UnrelatedRowsSeeded(store) &&
                   Visible(store, kTestTile) == kVisible,
               "a failed snapshot, as with disk-full or a missing backup, writes nothing");
    }
    {
        DrillStore store;
        store.fail_at = "journal";
        const Report report = SingleTileWrite(store, "/db", TestTarget());
        Expect(report.result == Result::journal_failed &&
                   Join(store.calls) == "read,snapshot,journal" && Visible(store, kTestTile) == kVisible,
               "a failed journal write stops before the transaction opens");
    }
    {
        DrillStore store;
        store.fail_at = "begin";
        const Report report = SingleTileWrite(store, "/db", TestTarget());
        Expect(report.result == Result::transaction_failed &&
                   Join(store.calls) == "read,snapshot,journal,begin" && UnrelatedRowsSeeded(store) &&
                   Visible(store, kTestTile) == kVisible,
               "SQLite contention on BEGIN IMMEDIATE leaves every row unchanged");
    }
    {
        DrillStore store;
        store.fail_at = "commit";
        const Report report = SingleTileWrite(store, "/db", TestTarget());
        Expect(report.result == Result::commit_failed && UnrelatedRowsSeeded(store) &&
                   Visible(store, kTestTile) == kVisible && Join(store.calls).find("rollback") != std::string::npos,
               "a failed commit rolls back and leaves every row unchanged");
    }
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.fail_at = "snapshot";
        const Report report = RestoreFromJournal(store, store.journal);
        Expect(report.result == Result::snapshot_failed && Visible(store, kTestTile) == kHidden &&
                   store.journal_on_disk,
               "a restore without a backup writes nothing and keeps the journal");
    }
    {
        Journal parsed;
        const std::string truncated = std::string(kJournalHeader) + "\ndatabase=/db\nsnapshot=/s\n";
        const std::string bad_value = std::string(kJournalHeader) +
                                      "\ndatabase=/db\nsnapshot=/s\nsuffix=1\ntitle_id=PPSA99200\n"
                                      "old_visible=2\nnew_visible=0\nend\n";
        Expect(!ParseJournal(truncated, parsed) && !ParseJournal(bad_value, parsed),
               "a corrupt or truncated journal is refused before any restore");
    }
}

void CheckOwnershipAndOrder() {
    DrillStore store;
    const Report written = SingleTileWrite(store, "/db", TestTarget());
    Expect(written.result == Result::ok && Visible(store, kTestTile) == kHidden && UnrelatedRowsSeeded(store),
           "the write hides only the test tile");
    Expect(Join(store.calls) == "read,snapshot,journal,begin,update,commit,read",
           "the snapshot and the journal exist before the transaction writes the row");

    const Report restored = RestoreFromJournal(store, store.journal);
    Expect(restored.result == Result::ok && Visible(store, kTestTile) == kVisible && UnrelatedRowsSeeded(store),
           "restore puts back only the test tile and leaves unrelated rows unchanged");
    Expect(store.retired && !store.journal_on_disk,
           "a successful restore retires the journal, so a later restore cannot undo a later change");

    DrillStore ordered;
    SingleTileWrite(ordered, "/db", TestTarget());
    ordered.calls.clear();
    RestoreFromJournal(ordered, ordered.journal);
    Expect(Join(ordered.calls) == "read,snapshot,begin,update,commit,read,retire",
           "the restore takes its snapshot before the transaction writes the row");

    DrillStore reused;
    SingleTileWrite(reused, "/db", TestTarget());
    reused.committed.erase(reused.committed.begin());
    reused.calls.clear();
    const Report refused = RestoreFromJournal(reused, reused.journal);
    Expect(refused.result == Result::precondition_failed && Join(reused.calls).find("update") == std::string::npos,
           "restore refuses a journal whose tile row no longer exists, and writes nothing");
}

void CheckDatabaseReplacement() {
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        Expect(SerializeJournal(store.journal).find("identity=dev-1:ino-1\n") != std::string::npos,
               "the journal records the database identity before the write");
    }
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.ReplaceDatabase();
        store.calls.clear();
        const Report refused = RestoreFromJournal(store, store.journal);
        Expect(refused.result != Result::ok && Visible(store, kTestTile) == kHidden && store.journal_on_disk &&
                   Join(store.calls).find("update") == std::string::npos,
               "restore refuses a replaced database, writes nothing and keeps the journal");
    }
    {
        DrillStore store;
        store.reports_identity = false;
        SingleTileWrite(store, "/db", TestTarget());
        store.ReplaceDatabase();
        const Report restored = RestoreFromJournal(store, store.journal);
        Expect(restored.result == Result::ok && Visible(store, kTestTile) == kVisible,
               "a journal without a recorded identity restores as before");
    }
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        Journal parsed;
        Expect(ParseJournal(SerializeJournal(store.journal), parsed) && parsed.identity == "dev-1:ino-1",
               "a journal with a recorded identity parses back with the identity");
        store.ReplaceDatabase();
        const Report refused = RestoreFromJournal(store, parsed);
        Expect(refused.result == Result::database_replaced && Visible(store, kTestTile) == kHidden,
               "a parsed journal refuses the replaced database");
    }
}

void CheckRestoreInjection() {
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.fail_at = "begin";
        const Report report = RestoreFromJournal(store, store.journal);
        Expect(report.result == Result::transaction_failed && Visible(store, kTestTile) == kHidden &&
                   store.journal_on_disk && UnrelatedRowsSeeded(store),
               "a restore that hits SQLite contention on BEGIN IMMEDIATE keeps the row hidden and the journal");
    }
    {
        DrillStore store;
        SingleTileWrite(store, "/db", TestTarget());
        store.fail_at = "commit";
        const Report report = RestoreFromJournal(store, store.journal);
        Expect(report.result == Result::commit_failed && Visible(store, kTestTile) == kHidden &&
                   store.journal_on_disk && UnrelatedRowsSeeded(store),
               "a restore whose commit fails rolls back, keeps the row hidden and keeps the journal");
    }
}

void CheckRecoveryFromJournalText() {
    const char* const points[] = {"journal", "begin", "update", "commit"};
    for (const char* point : points) {
        DrillStore store;
        store.die_after = point;
        SingleTileWrite(store, "/db", TestTarget());
        const std::string on_disk = SerializeJournal(store.journal);
        store.Restart();
        Journal parsed;
        const bool parsed_ok = ParseJournal(on_disk, parsed);
        const Report report = RestoreFromJournal(store, parsed);
        const std::string label = std::string("a daemon killed after ") + point +
                                  " is recovered from the journal file alone";
        Expect(parsed_ok && report.result == Result::ok && Visible(store, kTestTile) == kVisible &&
                   UnrelatedRowsSeeded(store),
               label.c_str());
    }
}

void CheckRecoveryToolVisible() {
    Target target;
    Expect(ValidateTarget("1", "PPSA98515", target) == TargetError::protected_title &&
               Eden::VisibilityPlan::IsProtected("PPSA98515"),
           "the write refuses the recovery tool title, so the recovery tool stays visible");
}

class ApplyStore final : public Eden::VisibilityApply::Store {
public:
    int visible = kVisible;
    std::vector<std::string> observed_titles;
    std::vector<std::string> updated_titles;

    bool AcquireLock(int) override { return true; }
    void ReleaseLock() override {}
    bool SentinelPresent() override { return false; }
    bool ReadSpace(std::uint64_t& free_bytes, std::uint64_t& database_bytes) override {
        free_bytes = 10ULL * 1024 * 1024;
        database_bytes = 1024;
        return true;
    }
    bool JournalMode(std::string& mode) override {
        mode = "delete";
        return true;
    }
    bool Observe(const std::string&, const std::string& title_id,
                 Eden::VisibilityApply::Observed& observed) override {
        observed_titles.push_back(title_id);
        observed.rows = 1;
        observed.visible = visible;
        return true;
    }
    bool WriteCache(const std::string&) override { return true; }
    bool Snapshot(std::string& snapshot_path) override {
        snapshot_path = "/out/reuse-snapshot.db";
        return true;
    }
    bool WriteJournal(const Eden::VisibilityApply::BatchJournal&) override { return true; }
    bool Begin() override { return true; }
    bool UpdateVisible(const Eden::VisibilityApply::Change& change, int& changed) override {
        changed = visible == change.from ? 1 : 0;
        if (changed == 1) {
            visible = change.to;
            updated_titles.push_back(change.title_id);
        }
        return true;
    }
    bool Commit() override { return true; }
    void Rollback() override {}
};

void CheckReusedTitleNotWritten() {
    constexpr const char* kReusedTile = "PPSA99204";
    const Eden::VisibilityPlan::Mapping mapping = Eden::VisibilityPlan::Resolve(
        {{kReusedTile, "PPSA98515", "/mnt/usb0/eden/roms/ReusedA.nsp", "switch"},
         {kReusedTile, "PPSA98515", "/mnt/usb0/eden/roms/ReusedB.nsp", "switch"},
         {kOtherTile, "PPSA98515", "/mnt/usb0/eden/roms/Zelda.nsp", "switch"}},
        {{"zelda-botw", "switch", "/mnt/usb0/eden/roms/Zelda.nsp"}}, {{"usb-games", "/mnt/usb0/eden/roms"}});
    const std::string csv = "schema_version,revision,game_key,system_or_core,user:1\n1,1,zelda-botw,switch,0\n";
    ApplyStore store;
    const Eden::VisibilityApply::OnceReport report =
        Eden::VisibilityApply::ApplyOnce(store, csv, nullptr, mapping, {"1"}, "/db", "drill-reuse", true);
    bool reused_observed = false;
    for (const std::string& title : store.observed_titles)
        if (title == kReusedTile) reused_observed = true;
    Expect(report.batch.result == Eden::VisibilityApply::Result::ok && !reused_observed &&
               store.updated_titles == std::vector<std::string>{kOtherTile},
           "apply-once never observes or writes a title ID used by two tiles, and the other tile still hides");
}

void CheckCorruptCachedMatrix() {
    const std::string corrupt =
        "schema_version,revision,game_key,system_or_core,user:1\n1,1,g1,genesis,7\n";
    const Eden::VisibilityMatrix::Activation activation = Eden::VisibilityMatrix::Activate(corrupt, nullptr);
    Expect(!activation.ok, "a corrupt cached matrix does not activate, so no row is written from it");
}

} // namespace

int main() {
    CheckKillPoints();
    CheckRestoreKillPoints();
    CheckPreexistingStates();
    CheckFailureInjection();
    CheckOwnershipAndOrder();
    CheckDatabaseReplacement();
    CheckRestoreInjection();
    CheckRecoveryFromJournalText();
    CheckRecoveryToolVisible();
    CheckReusedTitleNotWritten();
    CheckCorruptCachedMatrix();
    if (failures != 0) {
        std::printf("FAIL %d drill check(s)\n", failures);
        return 1;
    }
    std::printf("PASS visibility drill checks\n");
    return 0;
}
