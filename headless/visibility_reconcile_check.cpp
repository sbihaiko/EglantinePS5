// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the reconcile timer, retry bounds and conflict report (visibility_reconcile.h, spec #195,
// issue #214). No console is needed: the store is a fake with one row that a registration can reset.
#include "visibility_reconcile.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace Eden::VisibilityReconcile;
namespace VA = Eden::VisibilityApply;
namespace VP = Eden::VisibilityPlan;

namespace {

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

constexpr const char* kDatabase = "/system_data/priv/mms/app.db";
constexpr const char* kTitle = "PPSA99200";
constexpr const char* kCsv =
    "schema_version,revision,game_key,system_or_core,user:1\n1,1,g1,genesis,0\n";
constexpr std::uint64_t kMiB = 1024 * 1024;

VP::Mapping Mapping() {
    VP::Mapping mapping;
    mapping.tiles.push_back(VP::TileRow{kTitle, VP::Status::mapped, "g1", false, false});
    return mapping;
}

class RegistryStore final : public VA::Store {
public:
    int visible = 1;
    int writes = 0;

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
    bool Observe(const std::string&, const std::string&, VA::Observed& observed) override {
        observed.rows = 1;
        observed.visible = visible;
        return true;
    }
    bool WriteCache(const std::string&) override { return true; }
    bool Snapshot(std::string& snapshot_path) override {
        snapshot_path = "/out/reconcile-snapshot.db";
        return true;
    }
    bool WriteJournal(const VA::BatchJournal&) override { return true; }
    bool Begin() override { return true; }
    bool UpdateVisible(const VA::Change& change, int& changed) override {
        changed = visible == change.from ? 1 : 0;
        pending_ = changed == 1;
        pending_to_ = change.to;
        return true;
    }
    bool Commit() override {
        if (pending_) {
            visible = pending_to_;
            ++writes;
        }
        pending_ = false;
        return true;
    }
    void Rollback() override { pending_ = false; }

private:
    bool pending_ = false;
    int pending_to_ = 0;
};

VA::OnceReport Tick(RegistryStore& store, Ledger& ledger, std::int64_t now_ms) {
    return ReconcileTick(store, kCsv, nullptr, Mapping(), {"1", "2"}, kDatabase, "op-214", true, true,
                         ledger, now_ms);
}

void CheckSwitch() {
    RegistryStore store;
    Ledger ledger;
    const VA::OnceReport off = ReconcileTick(store, kCsv, nullptr, Mapping(), {"1", "2"}, kDatabase,
                                             "op-214", true, false, ledger, 0);
    Expect(off.batch.result == VA::Result::disabled && store.writes == 0 && store.visible == 1,
           "with the reconcile switch off, the tick reads and writes nothing");
}

void CheckTimer() {
    Expect(kTickPeriodMs == 60000 && NextTickMs(0) == 60000 && NextTickMs(5000) == 65000,
           "the reconcile tick runs one period after the previous tick");
    Expect(kRestoreDeadlineMs == 63000,
           "a drift is restored within the 60 second tick period plus the 3 second lock timeout");
}

void CheckRegistrationReset() {
    RegistryStore store;
    Ledger ledger;
    const VA::OnceReport first = Tick(store, ledger, 0);
    Expect(first.batch.result == VA::Result::ok && store.visible == 0 && store.writes == 1,
           "the first tick hides the tile for the managed user");

    store.visible = 1;
    const VA::OnceReport second = Tick(store, ledger, kTickPeriodMs);
    Expect(second.batch.result == VA::Result::ok && store.visible == 0 && store.writes == 2,
           "the next tick restores the hidden value after a registration reset");
    Expect(ledger.Conflicts().empty(), "a single reset is not a conflict");
}

void CheckForwarderRecreation() {
    RegistryStore store;
    Ledger ledger;
    Tick(store, ledger, 0);
    store.visible = 1;
    const VA::OnceReport recreated = Tick(store, ledger, kTickPeriodMs);
    Expect(recreated.batch.result == VA::Result::ok && store.visible == 0,
           "a recreated forwarder that resets the tile is restored to hidden by the next tick");
}

void CheckFightHold() {
    RegistryStore store;
    Ledger ledger;
    for (std::int64_t now = 0; now <= 2 * kTickPeriodMs; now += kTickPeriodMs) {
        store.visible = 1;
        Tick(store, ledger, now);
    }
    Expect(store.writes == 3, "three writes in a row reach the first strike");

    store.visible = 1;
    const VA::OnceReport held = Tick(store, ledger, 3 * kTickPeriodMs);
    Expect(held.batch.changes.empty() && store.visible == 1 && store.writes == 3,
           "a row in its hold is left alone while the hold lasts");

    store.visible = 1;
    const VA::OnceReport resumed = Tick(store, ledger, 7 * kTickPeriodMs);
    Expect(resumed.batch.result == VA::Result::ok && store.visible == 0 && store.writes == 4,
           "the hold ends and the row is restored");
}

void DriveToPersistent(RegistryStore& store, Ledger& ledger) {
    for (int tick = 0; tick < 40; ++tick) {
        store.visible = 1;
        Tick(store, ledger, tick * kTickPeriodMs);
    }
}

void CheckPersistentConflict() {
    RegistryStore store;
    Ledger ledger;
    DriveToPersistent(store, ledger);
    const std::vector<VA::ConflictRow> conflicts = ledger.Conflicts();
    Expect(conflicts.size() == 1 && conflicts[0].title_id == kTitle &&
               conflicts[0].conflict == VA::Conflict::persistent_rewrite,
           "a row that registration keeps resetting becomes one persistent conflict");
    Expect(store.writes == 9,
           "the filter writes the row at most nine times before it reports the conflict");
}

void CheckStatus() {
    RegistryStore store;
    Ledger ledger;
    DriveToPersistent(store, ledger);
    VA::Status status;
    status.active_user = "1";
    status.desired_generation = 7;
    status.applied_generation = 6;
    status.cache_age_seconds = 120;
    status.last_error = "verify_failed";
    status.restore_available = true;
    status.conflicts = ledger.Conflicts();
    Expect(VA::SerializeStatus(status) ==
               "active_user=1\ndesired_generation=7\napplied_generation=6\n"
               "cache_age_seconds=120\nlast_error=verify_failed\nrestore_available=yes\n"
               "conflict=0000000001|PPSA99200|persistent_rewrite\n",
           "status lists the persistent conflict after the existing fields");
}

} // namespace

int main() {
    CheckSwitch();
    CheckTimer();
    CheckRegistrationReset();
    CheckForwarderRecreation();
    CheckFightHold();
    CheckPersistentConflict();
    CheckStatus();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
