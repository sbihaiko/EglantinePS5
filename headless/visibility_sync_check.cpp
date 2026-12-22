// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the sync step (spec #195, issue #240): one fetch of the sheet through the sheet
// client with a stub transport, then apply-once through the console adapter against a fixture
// database. Covers fresh, not modified, throttled, failed with a cache and failed with no cache.
// Runs in CI only.
#include "tile_filter/sync_once.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"
#include "visibility_poll.h"

#include <sqlite3.h>
#include <sys/stat.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

namespace TF = Eden::TileFilter;
namespace VP = Eden::VisibilityPoll;

int failures = 0;

void Expect(bool condition, const char* what) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", what);
    if (!condition) ++failures;
}

const std::string kDirectory = "sync-check";
const std::string kDatabase = kDirectory + "/app.db";
const std::string kCache = kDirectory + "/cache.csv";
constexpr std::int64_t kNow = 1767225600; // 2026-01-01T00:00:00Z

const char* kMatrixRevision1 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,1,game-a,ps4,0,1\n"
    "1,1,game-b,ps4,1,1\n";

const char* kMatrixRevision2 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,2,game-a,ps4,1,1\n"
    "1,2,game-b,ps4,0,1\n";

const char* kRejectedDocument =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,3,game-a,ps4,2,1\n";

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

bool Exists(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0;
}

bool ExecSql(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

void ResetFiles() {
    for (const std::string& path : {kDatabase, kDatabase + "-journal", kCache,
                                    kDirectory + "/" + TF::kApplyRecordFile,
                                    kDirectory + "/" + TF::kApplyIndexFile,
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
        ExecSql(db, "INSERT INTO tbl_iconinfo_0000000001 VALUES ('PPSA00001', 1), ('PPSA00002', 1)") &&
        ExecSql(db, "INSERT INTO tbl_iconinfo_0000000002 VALUES ('PPSA00001', 1), ('PPSA00002', 1)");
    return sqlite3_close(db) == SQLITE_OK && ok;
}

bool SetVisible(const std::string& suffix, const std::string& title_id, int value) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return false;
    }
    // The matrix pads the user IDs 1 and 2 to the 10-digit table suffix (issue #245).
    const std::string sql = "UPDATE tbl_iconinfo_" + Eden::VisibilityMatrix::CanonicalUserId(suffix) +
                            " SET visible = " +
                            std::to_string(value) + " WHERE titleId = '" + title_id + "'";
    const bool ok = ExecSql(db, sql.c_str());
    return sqlite3_close(db) == SQLITE_OK && ok;
}

int Visible(const std::string& suffix, const std::string& title_id) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }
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

Eden::VisibilityPlan::Mapping BuildMapping() {
    using namespace Eden::VisibilityPlan;
    return Resolve({{"PPSA00001", "PPSA98515", "/mnt/usb0/eden/roms/A.pkg", "ps4"},
                    {"PPSA00002", "PPSA98515", "/mnt/usb0/eden/roms/B.pkg", "ps4"}},
                   {{"game-a", "ps4", "/mnt/usb0/eden/roms/A.pkg"},
                    {"game-b", "ps4", "/mnt/usb0/eden/roms/B.pkg"}},
                   {{"usb-games", "/mnt/usb0/eden/roms"}});
}

// The number of batches the adapter recorded.
int Batches() {
    const std::string index = ReadText(kDirectory + "/" + TF::kApplyIndexFile);
    int lines = 0;
    for (char c : index)
        if (c == '\n') ++lines;
    return lines;
}

// One stub answer of the sheet transport and the last request it saw.
struct Stub {
    TF::TransportResponse next;
    TF::TransportRequest last;
    int requests = 0;
};

TF::SheetClient MakeClient(Stub& stub) {
    TF::SheetConfig config;
    config.fetch_enabled = true;
    config.export_url = TF::BuildExportUrl("1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-", "0");
    config.elf_sha256 = std::string(64, 'a');
    config.ca_source = "/system/common/cert/CA_LIST.cer";
    TF::Runtime runtime;
    runtime.transport = [&stub](const TF::TransportRequest& request) {
        stub.last = request;
        ++stub.requests;
        return stub.next;
    };
    runtime.ca_probe = []() { return TF::CaState{true, true}; };
    runtime.now_unix = []() -> std::int64_t { return kNow; };
    runtime.monotonic_ms = []() -> std::int64_t { return 0; };
    return TF::SheetClient(config, runtime);
}

TF::TransportResponse Answer(int status, const std::string& body = {}) {
    TF::TransportResponse response;
    response.status = status;
    response.body = body;
    return response;
}

TF::TransportResponse NetworkLost() {
    TF::TransportResponse response;
    response.code = TF::TransportCode::CouldNotConnect;
    return response;
}

} // namespace

int main() {
    mkdir(kDirectory.c_str(), 0777);
    ResetFiles();
    Expect(CreateFixture(), "fixture database is created");

    Stub stub;
    const TF::SheetClient client = MakeClient(stub);
    const Eden::VisibilityPlan::Mapping mapping = BuildMapping();

    TF::SyncContext context;
    context.options = TF::ApplyOptions{kDatabase, kDirectory, kCache, {}, {}};
    context.users = {"1", "2"};
    context.fetch = [&client](const VP::Validators& validators, bool had_failure, int attempt) {
        return client.Fetch(had_failure, attempt, &validators);
    };
    context.map = [&mapping](const Eden::VisibilityMatrix::Matrix&) { return mapping; };
    context.now_unix = []() -> std::int64_t { return kNow; };
    context.jitter_permille = 0;
    TF::SyncState state;

    // Failed fetch with no cache: no filtering and no write.
    stub.next = NetworkLost();
    TF::SyncResult result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Failed, "no cache: a lost network is a failed fetch");
    Expect(result.filter == VP::Filter::NoFiltering, "no cache: a failed fetch does no filtering");
    Expect(result.apply == TF::SyncApply::skipped, "no cache: a failed fetch does not call apply-once");
    Expect(result.exit_code != 0, "no cache: a failed fetch exits non-zero");
    Expect(!Exists(kCache), "no cache: a failed fetch writes no cache");
    Expect(Batches() == 0, "no cache: a failed fetch records no batch");
    Expect(Visible("1", "PPSA00001") == 1, "no cache: a failed fetch leaves the database unchanged");
    Expect(result.next_delay_ms == VP::BackoffMs(1), "no cache: a failed fetch starts the backoff");
    Expect(state.consecutive_failures == 1, "no cache: the failure is counted");

    // A rejected document with no cache: the whole document is validated before any write.
    stub.next = Answer(200, kRejectedDocument);
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Failed, "rejected document: a 200 with an invalid document is failed");
    Expect(result.apply == TF::SyncApply::skipped, "rejected document: apply-once is not called");
    Expect(!Exists(kCache), "rejected document: no cache is written");
    Expect(Batches() == 0, "rejected document: no batch is recorded");
    Expect(result.next_delay_ms == VP::BackoffMs(2), "rejected document: the backoff doubles");

    // Fresh: the valid document is applied through the adapter and cached.
    stub.next = Answer(200, kMatrixRevision1);
    stub.next.etag = "\"rev-1\"";
    stub.next.last_modified = "Thu, 01 Jan 2026 00:00:00 GMT";
    result = TF::RunSyncOnce(context, state);
    Expect(stub.last.if_none_match.empty(), "fresh: no validator is sent without a cache");
    Expect(result.kind == VP::Kind::Fresh, "fresh: a 200 with a valid document is fresh");
    Expect(result.filter == VP::Filter::Matrix, "fresh: the fetched matrix is the filter");
    Expect(result.apply == TF::SyncApply::fetched, "fresh: apply-once runs on the fetched document");
    Expect(result.apply_exit == 0 && result.exit_code == 0, "fresh: apply-once exits 0");
    Expect(ReadText(kCache) == kMatrixRevision1, "fresh: the document is cached to disk");
    Expect(Batches() == 1, "fresh: the adapter records one batch");
    Expect(Visible("1", "PPSA00001") == 0, "fresh: the game is hidden for user 1");
    Expect(Visible("2", "PPSA00001") == 1, "fresh: the game stays visible for user 2");
    Expect(state.consecutive_failures == 0, "fresh: the failure count resets");
    Expect(result.next_delay_ms == VP::PollDelayMs(0), "fresh: the next fetch is one poll period away");
    Expect(state.validators.etag == "\"rev-1\"", "fresh: the ETag is kept for the next fetch");

    // Not modified: the validator is sent, and nothing is written.
    stub.next = Answer(304);
    const std::string log_before = ReadText(kDirectory + "/" + TF::kApplyLogFile);
    result = TF::RunSyncOnce(context, state);
    Expect(stub.last.if_none_match == "\"rev-1\"", "not modified: the cached ETag is sent");
    Expect(stub.last.if_modified_since == "Thu, 01 Jan 2026 00:00:00 GMT",
           "not modified: the cached Last-Modified is sent");
    Expect(result.kind == VP::Kind::NotModified, "not modified: a 304 with a cache is not modified");
    Expect(result.filter == VP::Filter::KeepCachedMatrix, "not modified: the cached matrix is kept");
    Expect(result.apply == TF::SyncApply::skipped, "not modified: apply-once is not called");
    Expect(result.exit_code == 0, "not modified: the step exits 0");
    Expect(ReadText(kCache) == kMatrixRevision1, "not modified: the cache is unchanged");
    Expect(Batches() == 1, "not modified: no batch is recorded");
    Expect(ReadText(kDirectory + "/" + TF::kApplyLogFile) == log_before,
           "not modified: the adapter writes no log line");
    Expect(result.next_delay_ms == VP::PollDelayMs(0), "not modified: the next fetch is one poll period away");

    // Throttled: the cache stays, the wait is Retry-After capped at one hour, and no backoff starts.
    stub.next = Answer(429);
    stub.next.retry_after = "7200";
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Throttled, "throttled: a 429 is throttled");
    Expect(result.filter == VP::Filter::KeepCachedMatrix, "throttled: the cached matrix is kept");
    Expect(result.apply == TF::SyncApply::skipped, "throttled: apply-once is not called");
    Expect(ReadText(kCache) == kMatrixRevision1, "throttled: the cache is unchanged");
    Expect(Batches() == 1, "throttled: no batch is recorded");
    Expect(result.next_delay_ms == VP::kRetryAfterCapMs, "throttled: Retry-After is capped at one hour");
    Expect(state.consecutive_failures == 0, "throttled: no backoff starts");
    stub.next = Answer(503);
    stub.next.retry_after = "120";
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Throttled, "throttled: a 503 is throttled");
    Expect(result.next_delay_ms == 120000, "throttled: a short Retry-After is honoured");
    Expect(state.consecutive_failures == 0, "throttled: a second throttle starts no backoff");

    // Failed fetch with a cache: the cached matrix is applied, and it repairs a drift.
    Expect(SetVisible("1", "PPSA00001", 1), "a drift sets the hidden game visible again");
    stub.next = NetworkLost();
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Failed, "cache: a lost network is a failed fetch");
    Expect(result.filter == VP::Filter::KeepCachedMatrix, "cache: a failed fetch keeps the cached matrix");
    Expect(result.apply == TF::SyncApply::cached, "cache: apply-once runs on the cached matrix");
    Expect(result.apply_exit == 0, "cache: apply-once exits 0");
    Expect(Visible("1", "PPSA00001") == 0, "cache: the cached matrix hides the game again");
    Expect(ReadText(kCache) == kMatrixRevision1, "cache: the cache keeps the cached matrix");
    Expect(state.consecutive_failures == 1, "cache: the failed fetch starts the backoff");
    Expect(result.next_delay_ms == VP::BackoffMs(1), "cache: the backoff is one step");

    // A rejected document with a cache leaves the cache unchanged and applies the cached matrix.
    stub.next = Answer(200, kRejectedDocument);
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Failed, "cache: a rejected document is a failed fetch");
    Expect(result.apply == TF::SyncApply::cached, "cache: a rejected document applies the cached matrix");
    Expect(ReadText(kCache) == kMatrixRevision1, "cache: a rejected document leaves the cache unchanged");

    // A new revision replaces the cache and the rows.
    stub.next = Answer(200, kMatrixRevision2);
    stub.next.etag = "\"rev-2\"";
    result = TF::RunSyncOnce(context, state);
    Expect(result.kind == VP::Kind::Fresh && result.apply_exit == 0, "revision 2: apply-once exits 0");
    Expect(ReadText(kCache) == kMatrixRevision2, "revision 2: the cache holds revision 2");
    // The batch only hides until the ownership ledger exists, so game-a stays as it was.
    Expect(Visible("1", "PPSA00002") == 0, "revision 2: game-b is hidden for user 1");
    Expect(Visible("2", "PPSA00002") == 1, "revision 2: game-b stays visible for user 2");
    Expect(state.validators.etag == "\"rev-2\"", "revision 2: the new ETag is kept");

    // An older revision is a valid document, but the adapter refuses it before any write.
    stub.next = Answer(200, kMatrixRevision1);
    stub.next.etag = "\"rev-1\"";
    const int batches_before = Batches();
    result = TF::RunSyncOnce(context, state);
    Expect(result.apply == TF::SyncApply::fetched && result.apply_exit != 0,
           "stale revision: the adapter refuses the older document");
    Expect(ReadText(kCache) == kMatrixRevision2, "stale revision: the cache is unchanged");
    Expect(Batches() == batches_before, "stale revision: no batch is recorded");
    Expect(state.validators.etag.empty(), "stale revision: the refused document's ETag is not kept");

    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
