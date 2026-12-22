// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the fixed title allowlist (spec #195, issue #243): the single-tile write, the catalog
// and apply-once accept an allowlisted title ID outside PPSA and CUSA only when the switch is on. Every
// other ID stays refused with bad_title, and a protected app stays visible. sync and watch load the
// catalog with the same switch (issue #248). No console is needed.
#include "tile_filter/plan_inputs.h"
#include "visibility_apply.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"
#include "visibility_scan.h"
#include "visibility_write.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace VA = Eden::VisibilityApply;
namespace VM = Eden::VisibilityMatrix;
namespace VP = Eden::VisibilityPlan;
namespace VS = Eden::VisibilityScan;
namespace VW = Eden::VisibilityWrite;
namespace TF = Eden::TileFilter;

namespace {

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

VW::TargetError Validate(std::string_view title_id, bool allowlist) {
    VW::Target target;
    return VW::ValidateTarget("user1", title_id, target, allowlist);
}

void CheckConstant() {
    const std::vector<std::string_view> expected = {"ORBT00001", "NPXS40075", "NPXS40047"};
    std::vector<std::string_view> listed;
    for (std::string_view id : VP::kAllowlistedTitles) listed.push_back(id);
    Expect(listed == expected, "the allowlist holds ORBT00001, NPXS40075 and NPXS40047 only");
    Expect(std::strcmp(VP::kAllowlistSwitch, "EDEN_VISIBILITY_ALLOWLIST") == 0,
           "the allowlist switch is EDEN_VISIBILITY_ALLOWLIST");
    for (std::string_view id : VP::kAllowlistedTitles)
        Expect(!VP::IsProtected(id), "an allowlisted ID is not a protected app");
}

void CheckSingleWrite() {
    for (std::string_view id : VP::kAllowlistedTitles) {
        Expect(Validate(id, true) == VW::TargetError::none,
               "the write accepts an allowlisted ID with the switch on");
        Expect(Validate(id, false) == VW::TargetError::bad_title,
               "the write refuses an allowlisted ID with the switch off");
    }
    VW::Target target;
    Expect(VW::ValidateTarget("user1", "ORBT00001", target, true) == VW::TargetError::none &&
               target.title_id == "ORBT00001" && target.table == "tbl_iconinfo_user1",
           "an allowlisted target names its row and table");
    for (const char* id : {"NPXS40001", "ORBT00002", "orbt00001", "ABCD12345", "ORBT000010", "ORBT0000"}) {
        Expect(Validate(id, true) == VW::TargetError::bad_title,
               "the write refuses an ID outside PPSA, CUSA and the allowlist");
    }
    Expect(Validate("PPSA99200", true) == VW::TargetError::none &&
               Validate("CUSA00001", false) == VW::TargetError::none,
           "PPSA and CUSA IDs stay accepted either way");
    Expect(Validate("PPSA98515", true) == VW::TargetError::protected_title &&
               Validate("PPSA98515", false) == VW::TargetError::protected_title,
           "the write refuses the protected app with the switch on or off");
    Expect(VW::ValidateTarget("bad suffix", "ORBT00001", target, true) == VW::TargetError::bad_suffix,
           "an allowlisted ID still needs a valid table suffix");
}

void CheckJournal() {
    const std::string text = "eglantineps5-tile-filter-journal 1\n"
                             "database=/system_data/priv/mms/app.db\n"
                             "snapshot=/data/s.db\n"
                             "suffix=user1\n"
                             "title_id=ORBT00001\n"
                             "old_visible=1\n"
                             "new_visible=0\n"
                             "end\n";
    VW::Journal journal;
    Expect(VW::ParseJournal(text, journal) && journal.target.title_id == "ORBT00001",
           "the restore reads a journal of an allowlisted ID");
    std::string refused = text;
    refused.replace(refused.find("ORBT00001"), 9, "NPXS40001");
    Expect(!VW::ParseJournal(refused, journal), "the restore refuses a journal of an unlisted ID");
}

const char* kMatrix = "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n"
                      "1,1,orbit-store,app,1,0\n"
                      "1,1,playstation-store,app,1,0\n";

void CheckCatalogAndPlan() {
    const std::string catalog_text = "user alice\nuser bob\n"
                                     "native orbit-store ORBT00001\n"
                                     "native playstation-store NPXS40047\n";
    VS::Catalog catalog;
    Expect(!VS::ParseCatalog(catalog_text, catalog),
           "the catalog refuses an allowlisted native line with the switch off");
    Expect(!VS::ParseCatalog(catalog_text, catalog, false),
           "the catalog refuses an allowlisted native line with the switch passed off");
    Expect(VS::ParseCatalog(catalog_text, catalog, true) && catalog.natives.size() == 2,
           "the catalog accepts allowlisted native lines with the switch on");
    VS::Catalog refused;
    Expect(!VS::ParseCatalog("native other NPXS40001\n", refused, true),
           "the catalog refuses an unlisted native ID with the switch on");

    const VM::Result matrix = VM::Parse(kMatrix);
    Expect(matrix.ok, "the fixture matrix parses");
    std::vector<VP::CatalogGame> games;
    for (const VM::Game& row : matrix.matrix.games) games.push_back({row.game_key, row.system_or_core, {}});
    std::vector<VP::NativeGame> natives = catalog.natives;
    natives.push_back({"protected-game", "PPSA98515"});
    const VP::Mapping mapping = VP::Resolve({}, games, {}, natives);
    bool orbit_mapped = false;
    for (const VP::GameRow& row : mapping.games)
        if (row.game_key == "orbit-store" && row.status == VP::Status::mapped && row.title_id == "ORBT00001")
            orbit_mapped = true;
    Expect(orbit_mapped, "an allowlisted native ID maps its game key");

    const std::vector<VP::UserPlan> plans = VP::Plan(mapping, matrix.matrix, catalog.users);
    const VP::UserPlan* bob = nullptr;
    for (const VP::UserPlan& plan : plans)
        if (plan.user_id == "bob") bob = &plan;
    bool store_hidden = false;
    bool protected_visible = false;
    for (const VP::PlanRow& row : bob != nullptr ? bob->rows : std::vector<VP::PlanRow>{}) {
        if (row.title_id == "NPXS40047" && row.action == VP::Action::hidden) store_hidden = true;
        if (row.title_id == "PPSA98515" && row.action == VP::Action::visible) protected_visible = true;
    }
    Expect(store_hidden, "the plan hides an allowlisted tile for a user who does not see it");
    Expect(protected_visible, "the protected app stays visible whatever the matrix says");
}

// sync and watch (issue #248) load the catalog through LoadCatalog. With the switch on, an
// allowlisted native line is read and its row is planned. With the switch off, the catalog stays refused.
void CheckSyncCatalog() {
    const std::string path = "allowlist-sync-catalog.txt";
    std::FILE* file = std::fopen(path.c_str(), "wb");
    const std::string text = "user alice\nuser bob\nnative orbit-store ORBT00001\n";
    Expect(file != nullptr && std::fwrite(text.data(), 1, text.size(), file) == text.size() &&
               std::fclose(file) == 0,
           "the sync catalog fixture is written");

    setenv(VP::kAllowlistSwitch, "1", 1);
    VS::Catalog catalog;
    const bool loaded = TF::LoadCatalog(path.c_str(), catalog);
    Expect(loaded && catalog.natives.size() == 1,
           "sync reads an allowlisted catalog line with the switch on");
    const VM::Result matrix = VM::Parse(kMatrix);
    const VP::Mapping mapping = TF::MapMatrix(catalog, matrix.matrix, true, "allowlist-sync-no-forwarders");
    const std::vector<VP::UserPlan> plans = VP::Plan(mapping, matrix.matrix, catalog.users);
    bool planned = false;
    for (const VP::UserPlan& plan : plans)
        for (const VP::PlanRow& row : plan.rows)
            if (plan.user_id == "bob" && row.title_id == "ORBT00001" && row.action == VP::Action::hidden)
                planned = true;
    Expect(planned, "sync plans the allowlisted row with the switch on");

    for (const char* off : {"0", ""}) {
        setenv(VP::kAllowlistSwitch, off, 1);
        VS::Catalog refused;
        Expect(!TF::LoadCatalog(path.c_str(), refused),
               "sync refuses an allowlisted catalog line with the switch off");
    }
    unsetenv(VP::kAllowlistSwitch);
    VS::Catalog unset;
    Expect(!TF::LoadCatalog(path.c_str(), unset),
           "sync refuses an allowlisted catalog line with the switch unset");
    VS::Catalog plain;
    Expect(TF::LoadCatalog(nullptr, plain) == false, "sync refuses an unset catalog path");
    std::remove(path.c_str());
}

void CheckApplyOnce() {
    const std::vector<VA::Desired> desired = {
        {"user1", "ORBT00001", VW::kHidden},
        {"user1", "NPXS40001", VW::kHidden},
        {"user1", "PPSA98515", VW::kHidden},
    };
    std::vector<VA::Observed> observed;
    for (const VA::Desired& want : desired) observed.push_back({want.suffix, want.title_id, 1, VW::kVisible, false});
    const VA::PlanResult plan = VA::PlanChanges(desired, observed);
    Expect(plan.changes.size() == 1 && plan.changes[0].title_id == "ORBT00001",
           "apply-once hides an allowlisted ID");
    bool unlisted_refused = false;
    bool protected_refused = false;
    for (const VA::ConflictRow& row : plan.conflicts) {
        if (row.title_id == "NPXS40001" && row.conflict == VA::Conflict::invalid_target) unlisted_refused = true;
        if (row.title_id == "PPSA98515" && row.conflict == VA::Conflict::invalid_target) protected_refused = true;
    }
    Expect(unlisted_refused, "apply-once refuses an unlisted ID as an invalid target");
    Expect(protected_refused, "apply-once refuses to write the protected app");

    VA::BatchJournal journal;
    journal.database = "/system_data/priv/mms/app.db";
    journal.snapshot = "/data/s.db";
    journal.operation = "apply-1";
    journal.changes = plan.changes;
    VA::BatchJournal parsed;
    Expect(VA::ParseBatch(VA::SerializeBatch(journal), parsed) && parsed.changes.size() == 1 &&
               parsed.changes[0].title_id == "ORBT00001",
           "restore reads a batch record that holds an allowlisted ID");
}

} // namespace

int main() {
    CheckConstant();
    CheckSingleWrite();
    CheckJournal();
    CheckCatalogAndPlan();
    CheckSyncCatalog();
    CheckApplyOnce();
    if (failures != 0) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all allowlist checks passed\n");
    return 0;
}
