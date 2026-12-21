// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the single-tile visibility write, journal and restore (visibility_write.h, spec #195,
// issue #208). No console is needed: the store is a fake that records every call in order.
#include "visibility_write.h"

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

class FakeStore final : public Store {
public:
    std::vector<int> rows{kVisible};
    int update_changes = 1;
    bool commit_applies = true;
    bool snapshot_ok = true;
    bool journal_ok = true;
    bool commit_ok = true;
    std::vector<std::string> calls;
    Journal written;
    bool journal_written = false;

    bool Snapshot(std::string& snapshot_path) override {
        calls.push_back("snapshot");
        snapshot_path = "/out/visibility-write-snapshot.db";
        return snapshot_ok;
    }
    bool ReadRows(const Target&, std::vector<int>& visible_values) override {
        calls.push_back("read");
        visible_values = rows;
        return true;
    }
    bool WriteJournal(const Journal& journal) override {
        calls.push_back("journal");
        written = journal;
        journal_written = true;
        return journal_ok;
    }
    bool Begin() override {
        calls.push_back("begin");
        pending_ = false;
        return true;
    }
    bool UpdateVisible(const Target&, int new_value, int expected_value, int& changed) override {
        calls.push_back("update(" + std::to_string(new_value) + "," +
                        std::to_string(expected_value) + ")");
        changed = update_changes;
        pending_ = changed == 1;
        pending_value_ = new_value;
        return true;
    }
    bool Commit() override {
        calls.push_back("commit");
        if (!commit_ok) return false;
        if (pending_ && commit_applies) rows = {pending_value_};
        pending_ = false;
        return true;
    }
    void Rollback() override {
        calls.push_back("rollback");
        pending_ = false;
    }
    bool RetireJournal() override {
        calls.push_back("retire");
        return true;
    }

private:
    bool pending_ = false;
    int pending_value_ = 0;
};

Target ValidTarget() {
    Target target;
    const TargetError error = ValidateTarget("1", "PPSA99200", target);
    Expect(error == TargetError::none, "ValidateTarget accepts suffix 1 and forwarder PPSA99200");
    return target;
}

void CheckTargets() {
    Target target;
    Expect(ValidateTarget("1", "PPSA99200", target) == TargetError::none &&
               target.table == "tbl_iconinfo_1" && target.title_id == "PPSA99200",
           "the target names table tbl_iconinfo_1 and title PPSA99200");
    Expect(ValidateTarget("1; DROP TABLE x", "PPSA99200", target) == TargetError::bad_suffix,
           "a suffix with SQL metacharacters is refused");
    Expect(ValidateTarget("", "PPSA99200", target) == TargetError::bad_suffix,
           "an empty suffix is refused");
    Expect(ValidateTarget("1", "PPSA9920", target) == TargetError::bad_title,
           "a title ID with four digits is refused");
    Expect(ValidateTarget("1", "PPSA99200'", target) == TargetError::bad_title,
           "a title ID with a quote is refused");
    Expect(ValidateTarget("1", "PPSA98515", target) == TargetError::protected_title,
           "the protected EglantinePS5 app is refused");
}

void CheckSql() {
    const Target target = ValidTarget();
    Expect(SelectSql(target) == "SELECT visible FROM tbl_iconinfo_1 WHERE titleId = ?1",
           "the select reads only visible for the one key");
    Expect(UpdateSql(target) ==
               "UPDATE tbl_iconinfo_1 SET visible = ?1 WHERE titleId = ?2 AND visible = ?3",
           "the update sets only visible and checks the expected old value");
}

void CheckJournalFormat() {
    Journal journal;
    journal.database = "/system_data/priv/mms/app.db";
    journal.snapshot = "/data/eglantineps5/tile-filter/visibility-write-snapshot.db";
    journal.target = ValidTarget();
    journal.old_visible = kVisible;
    journal.new_visible = kHidden;
    const std::string expected =
        "eglantineps5-tile-filter-journal 1\n"
        "database=/system_data/priv/mms/app.db\n"
        "snapshot=/data/eglantineps5/tile-filter/visibility-write-snapshot.db\n"
        "suffix=1\n"
        "title_id=PPSA99200\n"
        "old_visible=1\n"
        "new_visible=0\n"
        "end\n";
    Expect(SerializeJournal(journal) == expected, "the journal holds the old value and an end line");

    Journal parsed;
    Expect(ParseJournal(expected, parsed) && parsed.database == journal.database &&
               parsed.snapshot == journal.snapshot && parsed.target.table == "tbl_iconinfo_1" &&
               parsed.target.title_id == "PPSA99200" && parsed.old_visible == 1 &&
               parsed.new_visible == 0,
           "a journal parses back to the same fields");
    Expect(!ParseJournal("eglantineps5-tile-filter-journal 1\ndatabase=/x\nsnapshot=/y\n"
                         "suffix=1\ntitle_id=PPSA99200\nold_visible=1\nnew_visible=0\n",
                         parsed),
           "a torn journal without the end line is refused");
    Expect(!ParseJournal("eglantineps5-tile-filter-journal 1\ndatabase=/x\nsnapshot=/y\n"
                         "suffix=1\ntitle_id=PPSA99200\nold_visible=2\nnew_visible=0\nend\n",
                         parsed),
           "a journal with an old value other than 0 or 1 is refused");
}

void CheckWriteOrder() {
    FakeStore store;
    const Report report = SingleTileWrite(store, "/system_data/priv/mms/app.db", ValidTarget());
    Expect(report.result == Result::ok && report.old_visible == 1 && report.read_back == 0 &&
               !report.noop,
           "a single-tile write succeeds and reads back the hidden value");
    Expect(Join(store.calls) ==
               "read,snapshot,journal,begin,update(0,1),commit,read",
           "the snapshot and the journal come before the transaction and the update");
    Expect(store.journal_written && store.written.database == "/system_data/priv/mms/app.db" &&
               store.written.snapshot == "/out/visibility-write-snapshot.db" &&
               store.written.old_visible == 1 && store.written.new_visible == 0,
           "the journal names the database, the snapshot and the old value");
}

void CheckNoOpAndPreconditions() {
    FakeStore hidden;
    hidden.rows = {kHidden};
    const Report noop = SingleTileWrite(hidden, "/db", ValidTarget());
    Expect(noop.result == Result::ok && noop.noop && Join(hidden.calls) == "read",
           "a row already hidden causes no snapshot, no journal and no write");

    FakeStore duplicate;
    duplicate.rows = {kVisible, kVisible};
    const Report twice = SingleTileWrite(duplicate, "/db", ValidTarget());
    Expect(twice.result == Result::precondition_failed && Join(duplicate.calls) == "read",
           "a key that matches two rows stops before any write");

    FakeStore missing;
    missing.rows = {};
    const Report none = SingleTileWrite(missing, "/db", ValidTarget());
    Expect(none.result == Result::precondition_failed && Join(missing.calls) == "read",
           "a key that matches no row stops before any write");
}

void CheckOneRowGuard() {
    FakeStore nothing;
    nothing.update_changes = 0;
    const Report zero = SingleTileWrite(nothing, "/db", ValidTarget());
    Expect(zero.result == Result::rows_changed_mismatch &&
               Join(nothing.calls) == "read,snapshot,journal,begin,update(0,1),rollback",
           "an update that changes no row rolls back and does not commit");

    FakeStore two;
    two.update_changes = 2;
    const Report many = SingleTileWrite(two, "/db", ValidTarget());
    Expect(many.result == Result::rows_changed_mismatch &&
               Join(two.calls) == "read,snapshot,journal,begin,update(0,1),rollback",
           "an update that changes two rows rolls back and does not commit");
}

void CheckCommitAndVerify() {
    FakeStore failed_commit;
    failed_commit.commit_ok = false;
    const Report commit = SingleTileWrite(failed_commit, "/db", ValidTarget());
    Expect(commit.result == Result::commit_failed &&
               Join(failed_commit.calls) ==
                   "read,snapshot,journal,begin,update(0,1),commit,rollback",
           "a failed commit is reported and rolled back");

    FakeStore unverified;
    unverified.commit_applies = false;
    const Report verify = SingleTileWrite(unverified, "/db", ValidTarget());
    Expect(verify.result == Result::verify_failed && verify.read_back == 1,
           "a row that reads back as visible after commit fails verification");

    FakeStore no_snapshot;
    no_snapshot.snapshot_ok = false;
    const Report snapshot = SingleTileWrite(no_snapshot, "/db", ValidTarget());
    Expect(snapshot.result == Result::snapshot_failed && Join(no_snapshot.calls) == "read,snapshot",
           "a failed snapshot stops before the journal and the write");

    FakeStore no_journal;
    no_journal.journal_ok = false;
    const Report journal = SingleTileWrite(no_journal, "/db", ValidTarget());
    Expect(journal.result == Result::journal_failed &&
               Join(no_journal.calls) == "read,snapshot,journal",
           "a failed journal write stops before the transaction opens");
}

void CheckRestore() {
    FakeStore changed;
    changed.rows = {kHidden};
    Journal journal;
    journal.database = "/db";
    journal.snapshot = "/out/snap.db";
    journal.target = ValidTarget();
    journal.old_visible = kVisible;
    journal.new_visible = kHidden;
    const Report restored = RestoreFromJournal(changed, journal);
    Expect(restored.result == Result::ok && restored.read_back == 1 &&
               Join(changed.calls) == "read,snapshot,begin,update(1,0),commit,read,retire",
           "restore puts the journaled old value back when the row still holds the new value");

    FakeStore already;
    already.rows = {kVisible};
    const Report noop = RestoreFromJournal(already, journal);
    Expect(noop.result == Result::ok && noop.noop && Join(already.calls) == "read,retire",
           "restore leaves a row that already holds the old value alone");

    FakeStore foreign;
    foreign.rows = {kVisible, kHidden};
    const Report duplicate = RestoreFromJournal(foreign, journal);
    Expect(duplicate.result == Result::precondition_failed && Join(foreign.calls) == "read",
           "restore refuses a key that matches two rows");
}

void CheckRestoreAfterWrite() {
    FakeStore store;
    const Report written = SingleTileWrite(store, "/db", ValidTarget());
    Expect(written.result == Result::ok, "the write before the restore succeeds");
    const std::string text = SerializeJournal(store.written);
    Journal journal;
    Expect(ParseJournal(text, journal), "the journal written by the write parses");
    const Report restored = RestoreFromJournal(store, journal);
    Expect(restored.result == Result::ok && restored.read_back == 1 && store.rows.size() == 1 &&
               store.rows[0] == kVisible,
           "restore from the journal brings the old value back after the write");
}

} // namespace

int main() {
    CheckTargets();
    CheckSql();
    CheckJournalFormat();
    CheckWriteOrder();
    CheckNoOpAndPreconditions();
    CheckOneRowGuard();
    CheckCommitAndVerify();
    CheckRestore();
    CheckRestoreAfterWrite();
    if (failures != 0) {
        std::printf("FAIL %d check(s)\n", failures);
        return 1;
    }
    std::printf("PASS visibility write checks\n");
    return 0;
}
