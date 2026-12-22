// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the console apply adapter (spec #195, issue #239): apply-once, the sentinel refusal,
// status, disable and restore against a fixture database. Runs in CI only.
#include "tile_filter/apply_once.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"

#include <sqlite3.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

namespace TF = Eden::TileFilter;

int failures = 0;

void Expect(bool condition, const char* what) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", what);
    if (!condition) ++failures;
}

const std::string kDirectory = "apply-adapter-check";
const std::string kDatabase = kDirectory + "/app.db";
const std::string kMoved = kDirectory + "/app.db.moved";
const std::string kCache = kDirectory + "/cache.csv";
const std::string kMatrixFile = kDirectory + "/matrix.csv";
const std::string kOperation = "apply-test";

std::string RecordPath(const std::string& operation) {
    return kDirectory + "/" + TF::kApplyRecordPrefix + operation + ".txt";
}

const char* kMatrixRevision1 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,1,game-a,ps4,0,1\n"
    "1,1,game-b,ps4,1,1\n";

const char* kMatrixRevision2 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,2,game-a,ps4,1,1\n"
    "1,2,game-b,ps4,0,1\n";

const char* kMatrixRevision3 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,3,game-a,ps4,1,0\n"
    "1,3,game-b,ps4,0,1\n";

bool WriteText(const std::string& path, const std::string& text) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    return std::fclose(file) == 0 && ok;
}

std::string ReadText(const std::string& path) {
    std::string text;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return text;
    char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof buffer, file)) > 0) text.append(buffer, count);
    std::fclose(file);
    return text;
}

bool ExecSql(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

void ResetFiles() {
    for (const std::string& path : {kDatabase, kDatabase + "-journal", kMoved, kCache, kMatrixFile,
                                    kDirectory + "/" + TF::kApplyRecordFile,
                                    kDirectory + "/" + TF::kApplyIndexFile,
                                    RecordPath("apply-test"), RecordPath("apply-first"),
                                    RecordPath("apply-second"),
                                    RecordPath("own-hide"), RecordPath("own-show"),
                                    RecordPath("own-restore"), RecordPath("own-corrupt"),
                                    RecordPath("unlisted-hide"),
                                    kDirectory + "/" + TF::kApplyOwnedFile,
                                    kDirectory + "/" + TF::kApplyLogFile,
                                    kDirectory + "/" + TF::kApplySentinelFile,
                                    kDirectory + "/" + TF::kApplyLockFile})
        std::remove(path.c_str());
}

bool CreateFixture() {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        sqlite3_close(db);
        return false;
    }
    const bool ok =
        ExecSql(db, "CREATE TABLE tbl_iconinfo_0000000001 (titleId TEXT PRIMARY KEY, visible INTEGER)") &&
        ExecSql(db, "CREATE TABLE tbl_iconinfo_0000000002 (titleId TEXT PRIMARY KEY, visible INTEGER)") &&
        ExecSql(db, "INSERT INTO tbl_iconinfo_0000000001 VALUES ('PPSA00001', 1), ('PPSA00002', 0)") &&
        ExecSql(db, "INSERT INTO tbl_iconinfo_0000000002 VALUES ('PPSA00001', 1), ('PPSA00002', 1)");
    return sqlite3_close(db) == SQLITE_OK && ok;
}

// The visible value of one row, or -1 when the row or the table is missing.
int Visible(const std::string& suffix, const std::string& title_id) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }
    // The matrix pads the user IDs 1 and 2 to the 10-digit table suffix (issue #245).
    const std::string sql = "SELECT visible FROM tbl_iconinfo_" +
                            Eden::VisibilityMatrix::CanonicalUserId(suffix) + " WHERE titleId = ?1";
    sqlite3_stmt* statement = nullptr;
    int value = -1;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, title_id.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW) value = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

// Two games on two tiles. Each row lists the user 1 value first, then the user 2 value.
Eden::VisibilityPlan::Mapping BuildMapping() {
    using namespace Eden::VisibilityPlan;
    return Resolve({{"PPSA00001", "PPSA98515", "/mnt/usb0/eden/roms/A.pkg", "ps4"},
                    {"PPSA00002", "PPSA98515", "/mnt/usb0/eden/roms/B.pkg", "ps4"}},
                   {{"game-a", "ps4", "/mnt/usb0/eden/roms/A.pkg"},
                    {"game-b", "ps4", "/mnt/usb0/eden/roms/B.pkg"}},
                   {{"usb-games", "/mnt/usb0/eden/roms"}});
}

TF::ApplyOptions Options(const std::string& operation = kOperation, bool ownership = false) {
    return TF::ApplyOptions{kDatabase, kDirectory, kCache, kMatrixFile, operation, ownership, {}};
}

std::string OwnedText() { return ReadText(kDirectory + "/" + TF::kApplyOwnedFile); }

bool LogHas(const std::string& text) {
    return ReadText(kDirectory + "/" + TF::kApplyLogFile).find(text) != std::string::npos;
}

// Issue #251: the ownership ledger, with EDEN_VISIBILITY_OWNERSHIP on.
void CheckOwnership(const Eden::VisibilityPlan::Mapping& mapping, const std::vector<std::string>& users) {
    ResetFiles();
    Expect(CreateFixture(), "ownership fixture database is created");
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "ownership matrix revision 1 is written");
    Expect(TF::RunApplyOnce(Options("own-hide", true), mapping, users) == 0, "the hide batch exits 0");
    Expect(Visible("1", "PPSA00001") == 0, "the hide batch hides game-a for user 1");
    Expect(Visible("1", "PPSA00002") == 0, "a row hidden by another writer stays hidden");
    Expect(OwnedText().find("0000000001|PPSA00001\n") != std::string::npos,
           "the ledger holds the row the batch hid");
    Expect(OwnedText().find("PPSA00002") == std::string::npos,
           "the ledger does not hold the row another writer hid");
    Expect(LogHas("ownership=missing"), "the first batch logs a missing ledger");

    Expect(WriteText(kMatrixFile, kMatrixRevision2), "ownership matrix revision 2 is written");
    Expect(TF::RunApplyOnce(Options("own-show", true), mapping, users) == 0, "the show batch exits 0");
    Expect(Visible("1", "PPSA00001") == 1, "a second matrix shows the row the filter hid");
    Expect(OwnedText().find("0000000001|PPSA00001") == std::string::npos,
           "the shown row leaves the ledger");
    Expect(LogHas("ownership=ok"), "the second batch logs a readable ledger");

    Expect(WriteText(kMatrixFile, kMatrixRevision1), "ownership matrix revision 1 is written again");
    Expect(TF::RunApplyOnce(Options("own-restore", true), mapping, users) == 0, "the third batch hides again");
    Expect(OwnedText().find("0000000001|PPSA00001\n") != std::string::npos, "the ledger holds the row again");
    Expect(TF::RunApplyRestore(Options("own-restore", true), "own-restore") == 0, "restore exits 0");
    Expect(Visible("1", "PPSA00001") == 1, "restore sets the row back");
    Expect(OwnedText().find("0000000001|PPSA00001") == std::string::npos, "restore drops the row from the ledger");

    Expect(TF::RunApplyOnce(Options("own-corrupt", true), mapping, users) == 0, "a batch hides the row once more");
    Expect(WriteText(kDirectory + "/" + TF::kApplyOwnedFile, "not a ledger\n"), "the ledger is corrupted");
    Expect(WriteText(kMatrixFile, kMatrixRevision2), "ownership matrix revision 2 is written again");
    Expect(TF::RunApplyOnce(Options("own-show", true), mapping, users) == 0,
           "a batch with a corrupt ledger exits 0");
    Expect(Visible("1", "PPSA00001") == 0, "a corrupt ledger counts as empty, so the batch only hides");
    Expect(LogHas("ownership=corrupt"), "the batch logs the corrupt ledger");

    ResetFiles();
    Expect(CreateFixture(), "ownership-off fixture database is created");
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "ownership-off matrix revision 1 is written");
    Expect(TF::RunApplyOnce(Options("own-hide"), mapping, users) == 0, "the hide batch exits 0 with ownership off");
    Expect(OwnedText().empty(), "with ownership off no ledger is written");
    Expect(WriteText(kMatrixFile, kMatrixRevision2), "ownership-off matrix revision 2 is written");
    Expect(TF::RunApplyOnce(Options("own-show"), mapping, users) == 0, "the show batch exits 0 with ownership off");
    Expect(Visible("1", "PPSA00001") == 0, "with ownership off the batch only hides");
}

// Issue #256: EDEN_VISIBILITY_UNLISTED_HIDDEN lists user 1's table and hides the game tile no sheet row maps.
void CheckUnlisted(const Eden::VisibilityPlan::Mapping& mapping, const std::vector<std::string>& users) {
    ResetFiles();
    Expect(CreateFixture(), "unlisted fixture database is created");
    sqlite3* db = nullptr;
    const bool opened =
        sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK;
    Expect(opened &&
               ExecSql(db, "INSERT INTO tbl_iconinfo_0000000001 VALUES ('PPSA00003', 1), ('NPXS40075', 1), "
                           "('PPSA98515', 1)") &&
               ExecSql(db, "INSERT INTO tbl_iconinfo_0000000002 VALUES ('PPSA00003', 1)"),
           "the unlisted fixture adds a game with no sheet row, a system title and the emulator");
    sqlite3_close(db);
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "unlisted matrix revision 1 is written");
    TF::ApplyOptions options = Options("unlisted-hide", true);
    options.unlisted_users = {"0000000001"};
    Expect(TF::RunApplyOnce(options, mapping, users) == 0, "the unlisted batch exits 0");
    Expect(Visible("1", "PPSA00003") == 0, "a listed user hides a game tile with no sheet row");
    Expect(Visible("2", "PPSA00003") == 1, "a user that is not listed keeps the game tile");
    Expect(Visible("1", "NPXS40075") == 1, "a system title stays visible for a listed user");
    Expect(Visible("1", "PPSA98515") == 1, "the protected emulator stays visible for a listed user");
    Expect(Visible("1", "PPSA00001") == 0 && Visible("2", "PPSA00001") == 1,
           "mapped tiles follow the sheet with the unlisted switch on");
    Expect(OwnedText().find("0000000001|PPSA00003\n") != std::string::npos,
           "the unlisted hide enters the ownership ledger");
    Expect(LogHas(" unlisted=1\n"), "the apply line ends with the unlisted count");
}

} // namespace

int main() {
    mkdir(kDirectory.c_str(), 0777);
    ResetFiles();
    Expect(CreateFixture(), "fixture database is created");
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "matrix revision 1 is written to the matrix file");

    const Eden::VisibilityPlan::Mapping mapping = BuildMapping();
    const std::vector<std::string> users = {"1", "2"};
    const TF::ApplyOptions options = Options();

    Expect(TF::RunApplyOnce(options, mapping, users) == 0, "apply-once exits 0 on the fixture");
    Expect(Visible("1", "PPSA00001") == 0, "apply hides the game for user 1");
    Expect(Visible("1", "PPSA00002") == 0, "apply leaves a row it did not change as it was");
    Expect(Visible("2", "PPSA00001") == 1, "apply keeps the game visible for user 2");
    Expect(TF::RunStatus(options) == 0, "status exits 0 after apply");

    Expect(TF::RunDisable(options) == 0, "disable creates the sentinel");
    Expect(WriteText(kMatrixFile, kMatrixRevision2), "matrix revision 2 is written to the matrix file");
    Expect(TF::RunApplyOnce(options, mapping, users) != 0, "apply-once refuses while the sentinel exists");
    Expect(ReadText(kCache) == kMatrixRevision1, "a refused apply leaves the cache unchanged");
    Expect(Visible("1", "PPSA00001") == 0, "a refused apply leaves the database unchanged");
    std::remove((kDirectory + "/" + TF::kApplySentinelFile).c_str());

    Expect(TF::RunApplyRestore(options, "apply-other") != 0, "restore refuses another operation");
    Expect(Visible("1", "PPSA00001") == 0, "a refused restore leaves the database unchanged");

    Expect(std::rename(kDatabase.c_str(), kMoved.c_str()) == 0, "the database is moved aside");
    Expect(WriteText(kDatabase, ""), "an empty file replaces the database path");
    Expect(TF::RunApplyRestore(options, kOperation) != 0, "restore refuses a replaced database");
    std::remove(kDatabase.c_str());
    Expect(std::rename(kMoved.c_str(), kDatabase.c_str()) == 0, "the database is moved back");

    Expect(TF::RunApplyRestore(options, kOperation) == 0, "restore exits 0 for the batch operation");
    Expect(Visible("1", "PPSA00001") == 1, "restore sets back the row the batch changed");
    Expect(Visible("1", "PPSA00002") == 0, "restore leaves the row the batch did not change");
    Expect(Visible("2", "PPSA00001") == 1, "restore leaves user 2 as it was");
    Expect(TF::RunStatus(options) == 0, "status exits 0 after restore");

    ResetFiles();
    Expect(CreateFixture(), "restore-all fixture database is created");
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "restore-all matrix revision 1 is written");
    Expect(TF::RunApplyOnce(Options("apply-first"), mapping, users) == 0, "the first batch hides a row for user 1");
    Expect(WriteText(kMatrixFile, kMatrixRevision3), "matrix revision 3 is written to the matrix file");
    Expect(TF::RunApplyOnce(Options("apply-second"), mapping, users) == 0, "the second batch hides a row for user 2");
    Expect(Visible("1", "PPSA00001") == 0 && Visible("2", "PPSA00001") == 0,
           "both batches hide the game for their users before restore --all");

    Expect(TF::RunRestoreAll(options) == 0, "restore --all exits 0 for two batches");
    Expect(Visible("1", "PPSA00001") == 1, "restore --all sets back the row the first batch changed");
    Expect(Visible("2", "PPSA00001") == 1, "restore --all sets back the row the second batch changed");
    Expect(Visible("1", "PPSA00002") == 0, "restore --all leaves a row no batch changed");
    Expect(Visible("2", "PPSA00002") == 1, "restore --all leaves the other user's row no batch changed");

    ResetFiles();
    Expect(CreateFixture(), "restore-all ownership fixture database is created");
    Expect(WriteText(kMatrixFile, kMatrixRevision1), "restore-all ownership matrix revision 1 is written");
    Expect(TF::RunApplyOnce(Options("apply-first", true), mapping, users) == 0, "the owned batch hides a row");
    Expect(TF::RunRestoreAll(Options(kOperation, true)) == 0, "restore --all exits 0 with ownership on");
    Expect(OwnedText().find("PPSA00001") == std::string::npos, "restore --all drops the row from the ledger");

    CheckOwnership(mapping, users);
    CheckUnlisted(mapping, users);

    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
