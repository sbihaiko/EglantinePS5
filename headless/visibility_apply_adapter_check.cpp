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

TF::ApplyOptions Options(const std::string& operation = kOperation) {
    return TF::ApplyOptions{kDatabase, kDirectory, kCache, kMatrixFile, operation};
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

    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
