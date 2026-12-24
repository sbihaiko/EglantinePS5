// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the watch mode (spec #195, issue #241): the loop repeats the sync step of #240 on the
// poll schedule and runs a reconcile tick through apply-once with the visibility_reconcile.h ledger.
// A fake clock drives the loop, the sheet client runs on a stub transport, and the database is a
// fixture app.db. Runs in CI only. Issue #252 adds the callback of a good apply, which the autoload
// start uses to reset its failed-start counter.
#include "tile_filter/watch_loop.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"
#include "visibility_poll.h"
#include "visibility_reconcile.h"

#include <sqlite3.h>
#include <sys/stat.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace {

namespace TF = Eden::TileFilter;
namespace VP = Eden::VisibilityPoll;
namespace VR = Eden::VisibilityReconcile;
namespace Plan = Eden::VisibilityPlan;

int failures = 0;

void Expect(bool condition, const std::string& what) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", what.c_str());
    if (!condition) ++failures;
}

const std::string kDirectory = "watch-check";
const std::string kDatabase = kDirectory + "/app.db";
const std::string kCache = kDirectory + "/cache.csv";
constexpr std::int64_t kEpoch = 1767225600; // 2026-01-01T00:00:00Z
constexpr std::int64_t kMinute = 60000;

// game-a is hidden for user 1, game-c is hidden for both users.
const char* kMatrixRevision1 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,1,game-a,ps4,0,1\n"
    "1,1,game-b,ps4,1,1\n"
    "1,1,game-c,ps4,0,0\n";

// Revision 2 also hides game-b for user 2.
const char* kMatrixRevision2 =
    "schema_version,revision,game_key,system_or_core,user:1,user:2\n"
    "1,2,game-a,ps4,0,1\n"
    "1,2,game-b,ps4,1,0\n"
    "1,2,game-c,ps4,0,0\n";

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

bool ExecSql(const std::string& sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        sqlite3_close(db);
        return false;
    }
    const bool ok = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
    return sqlite3_close(db) == SQLITE_OK && ok;
}

// The matrix pads the user IDs 1 and 2 to the 10-digit table suffix (issue #245).
std::string Table(const std::string& user) { return Eden::VisibilityMatrix::CanonicalUserId(user); }

int Visible(const std::string& suffix, const std::string& title_id) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(kDatabase.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }
    const std::string sql = "SELECT visible FROM tbl_iconinfo_" + Table(suffix) + " WHERE titleId = ?1";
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

bool SetVisible(const std::string& suffix, const std::string& title_id, int value) {
    return ExecSql("UPDATE tbl_iconinfo_" + Table(suffix) + " SET visible = " + std::to_string(value) +
                   " WHERE titleId = '" + title_id + "'");
}

// A registration adds the row visible for every user, as #237 measured.
bool Register(const std::string& title_id) {
    return ExecSql("INSERT INTO tbl_iconinfo_" + Table("1") + " VALUES ('" + title_id + "', 1)") &&
           ExecSql("INSERT INTO tbl_iconinfo_" + Table("2") + " VALUES ('" + title_id + "', 1)");
}

// Removes the files of the previous scenario and creates a fixture with two registered tiles.
bool ResetFixture() {
    for (const std::string& path : {kDatabase, kDatabase + "-journal", kCache,
                                    kDirectory + "/" + TF::kApplyRecordFile,
                                    kDirectory + "/" + TF::kApplyIndexFile,
                                    kDirectory + "/" + TF::kApplyLogFile,
                                    kDirectory + "/" + TF::kApplySentinelFile,
                                    kDirectory + "/" + TF::kApplyLockFile})
        std::remove(path.c_str());
    return ExecSql("CREATE TABLE tbl_iconinfo_" + Table("1") +
                   " (titleId TEXT PRIMARY KEY, visible INTEGER)") &&
           ExecSql("CREATE TABLE tbl_iconinfo_" + Table("2") +
                   " (titleId TEXT PRIMARY KEY, visible INTEGER)") &&
           Register("PPSA00001") && Register("PPSA00002");
}

bool StopLoop() { return WriteText(kDirectory + "/" + TF::kApplySentinelFile, "disabled\n"); }

std::string ApplyLog() { return ReadText(kDirectory + "/" + TF::kApplyLogFile); }

bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// The tiles on the home screen. A registration appends one.
struct Tiles {
    std::vector<Plan::TileRecord> records = {
        {"PPSA00001", "PPSA98515", "/mnt/usb0/eden/roms/A.pkg", "ps4"},
        {"PPSA00002", "PPSA98515", "/mnt/usb0/eden/roms/B.pkg", "ps4"},
    };

    Plan::Mapping Map() const {
        return Plan::Resolve(records,
                             {{"game-a", "ps4", "/mnt/usb0/eden/roms/A.pkg"},
                              {"game-b", "ps4", "/mnt/usb0/eden/roms/B.pkg"},
                              {"game-c", "ps4", "/mnt/usb0/eden/roms/C.pkg"}},
                             {{"usb-games", "/mnt/usb0/eden/roms"}});
    }
};

// The stub sheet transport. The script picks the answer of each request.
struct Stub {
    std::function<TF::TransportResponse(int request)> script;
    std::vector<std::int64_t> request_ms;
    std::vector<std::string> if_none_match;
};

TF::TransportResponse Answer(int status, const std::string& body = {}, const std::string& etag = {}) {
    TF::TransportResponse response;
    response.status = status;
    response.body = body;
    response.etag = etag;
    return response;
}

TF::TransportResponse NetworkLost() {
    TF::TransportResponse response;
    response.code = TF::TransportCode::CouldNotConnect;
    return response;
}

// The fake clock. Each sleep moves it forward and then runs the scenario hook.
struct Clock {
    std::int64_t now_ms = 0;
    std::int64_t longest_sleep_ms = 0;
    std::function<void(std::int64_t)> hook;
};

struct Harness {
    Clock clock;
    Stub stub;
    Tiles tiles;
    TF::SheetClient client;
    TF::WatchContext context;

    explicit Harness(bool reconcile) : client(MakeClient()) {
        context.sync.options = TF::ApplyOptions{kDatabase, kDirectory, kCache, {}, {}};
        context.sync.users = {"1", "2"};
        context.sync.fetch = [this](const VP::Validators& validators, bool had_failure, int attempt) {
            return client.Fetch(had_failure, attempt, &validators);
        };
        context.sync.map = [this](const Eden::VisibilityMatrix::Matrix&) { return tiles.Map(); };
        context.sync.now_unix = [this]() -> std::int64_t { return kEpoch + clock.now_ms / 1000; };
        context.now_ms = [this]() { return clock.now_ms; };
        context.sleep_ms = [this](std::int64_t ms) {
            if (ms > clock.longest_sleep_ms) clock.longest_sleep_ms = ms;
            clock.now_ms += ms;
            if (clock.hook) clock.hook(clock.now_ms);
        };
        context.jitter_seed = 241;
        context.reconcile = reconcile;
    }

    TF::SheetClient MakeClient() {
        TF::SheetConfig config;
        config.fetch_enabled = true;
        config.export_url = TF::BuildExportUrl("1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-", "0");
        config.elf_sha256 = std::string(64, 'a');
        config.ca_source = "/system/common/cert/CA_LIST.cer";
        TF::Runtime runtime;
        runtime.transport = [this](const TF::TransportRequest& request) {
            stub.request_ms.push_back(clock.now_ms);
            stub.if_none_match.push_back(request.if_none_match);
            return stub.script(static_cast<int>(stub.request_ms.size()));
        };
        runtime.ca_probe = []() { return TF::CaState{true, true}; };
        runtime.now_unix = [this]() -> std::int64_t { return kEpoch + clock.now_ms / 1000; };
        runtime.monotonic_ms = []() -> std::int64_t { return 0; };
        return TF::SheetClient(config, runtime);
    }
};

// Runs one check the first time the clock reaches its time.
struct Step {
    std::int64_t at_ms;
    std::function<void()> run;
    bool done = false;
};

void RunSteps(std::vector<Step>& steps, std::int64_t now_ms) {
    for (Step& step : steps)
        if (!step.done && now_ms >= step.at_ms) {
            step.done = true;
            step.run();
        }
}

bool AllDone(const std::vector<Step>& steps) {
    for (const Step& step : steps)
        if (!step.done) return false;
    return true;
}

bool InPollWindow(std::int64_t delay_ms) {
    return delay_ms >= VP::PollDelayMs(-VP::kJitterPermille) &&
           delay_ms <= VP::PollDelayMs(VP::kJitterPermille);
}

// The poll schedule: 60 seconds with jitter, a failed-fetch backoff capped at 300 seconds, and
// Retry-After on a throttled answer. The reconcile tick is off.
void CheckPollSchedule() {
    Expect(ResetFixture(), "schedule: fixture database is created");
    Harness harness(false);
    constexpr int kFailures = 11;
    harness.stub.script = [](int request) {
        if (request == 1) return Answer(200, kMatrixRevision1, "\"rev-1\"");
        if (request <= 1 + kFailures) return NetworkLost();
        if (request == 2 + kFailures) {
            TF::TransportResponse throttled = Answer(429);
            throttled.retry_after = "120";
            return throttled;
        }
        return Answer(304);
    };
    harness.clock.hook = [&harness](std::int64_t) {
        if (harness.stub.request_ms.size() >= static_cast<std::size_t>(kFailures + 6)) StopLoop();
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);

    const std::vector<std::int64_t>& at = harness.stub.request_ms;
    Expect(at.size() >= static_cast<std::size_t>(kFailures + 6), "schedule: the loop repeats the sync step");
    Expect(at.size() > 0 && at[0] == 0, "schedule: the first sync runs at start");
    if (at.size() < static_cast<std::size_t>(kFailures + 6)) return;
    Expect(InPollWindow(at[1] - at[0]), "schedule: a fresh answer waits 60 seconds with jitter");
    bool backoff_ok = true;
    for (int failure = 1; failure <= kFailures; ++failure)
        if (at[1 + failure] - at[failure] != VP::BackoffMs(failure)) backoff_ok = false;
    Expect(backoff_ok, "schedule: each failed fetch doubles the backoff");
    Expect(at[1 + kFailures] - at[kFailures] == VP::kBackoffCapMs,
           "schedule: the backoff is capped at 300 seconds");
    Expect(at[2 + kFailures] - at[1 + kFailures] == 120000, "schedule: a throttled answer follows Retry-After");
    Expect(InPollWindow(at[3 + kFailures] - at[2 + kFailures]) &&
               InPollWindow(at[4 + kFailures] - at[3 + kFailures]),
           "schedule: a not-modified answer waits 60 seconds with jitter");
    bool jitter_varies = false;
    for (std::size_t i = 4 + kFailures; i < at.size(); ++i)
        if (at[i] - at[i - 1] != at[3 + kFailures] - at[2 + kFailures]) jitter_varies = true;
    Expect(jitter_varies || at.size() < static_cast<std::size_t>(kFailures + 6),
           "schedule: each poll draws its own jitter");
    Expect(harness.stub.if_none_match.back() == "\"rev-1\"", "schedule: the loop keeps the validators");
    Expect(harness.clock.longest_sleep_ms <= TF::kWatchSentinelPollMs,
           "schedule: the loop wakes at least once per second to check the sentinel");
    Expect(result.ticks == 0, "schedule: no reconcile tick runs when reconcile is off");
    Expect(result.stopped_by_sentinel && result.exit_code == 0, "schedule: the sentinel stops the loop");
    Expect(Contains(ApplyLog(), "TILE_FILTER watch result=stopped_by_sentinel"),
           "schedule: the loop exits with a log line");
}

// A sheet edit made during an outage keeps the cached matrix until the first good fetch. The wait before
// that fetch is the 300-second backoff cap.
void CheckEditAfterOutage() {
    Expect(ResetFixture(), "outage edit: fixture database is created");
    Harness harness(false);
    constexpr int kFailures = 11;
    bool held_during_outage = false;
    harness.stub.script = [&held_during_outage](int request) {
        if (request == 1) return Answer(200, kMatrixRevision1, "\"rev-1\"");
        if (request == 1 + kFailures) held_during_outage = Visible("2", "PPSA00002") == 1;
        if (request <= 1 + kFailures) return NetworkLost();
        return Answer(200, kMatrixRevision2, "\"rev-2\"");
    };
    harness.clock.hook = [&harness](std::int64_t) {
        if (harness.stub.request_ms.size() >= static_cast<std::size_t>(kFailures + 2)) StopLoop();
    };
    TF::RunWatch(harness.context);

    const std::vector<std::int64_t>& at = harness.stub.request_ms;
    Expect(at.size() >= static_cast<std::size_t>(kFailures + 2), "outage edit: the loop reaches the good fetch");
    if (at.size() < static_cast<std::size_t>(kFailures + 2)) return;
    Expect(held_during_outage, "outage edit: the cached matrix keeps game-b visible for user 2 during the outage");
    Expect(Visible("2", "PPSA00002") == 0, "outage edit: the edit hides game-b for user 2 at the good fetch");
    Expect(at[kFailures + 1] - at[kFailures] == VP::kBackoffCapMs,
           "outage edit: the wait before the good fetch is the 300-second cap");
}

// A new tile, an unlisted tile, a row changed by hand, the ledger hold and the persistent conflict.
void CheckReconcile() {
    Expect(ResetFixture(), "reconcile: fixture database is created");
    Harness harness(true);
    harness.stub.script = [](int request) {
        return request == 1 ? Answer(200, kMatrixRevision1, "\"rev-1\"") : Answer(304);
    };
    // A writer resets the row of game-a for user 1 one second after each tick from 61 s to 1441 s.
    std::int64_t last_reset_minute = 0;
    std::vector<Step> steps = {
        {1000, [] {
             Expect(Visible("1", "PPSA00001") == 0, "reconcile: the first sync hides game-a for user 1");
             Expect(Visible("2", "PPSA00001") == 1, "reconcile: game-a stays visible for user 2");
         }},
        {30000, [&harness] {
             Expect(Register("PPSA00003") && Register("PPSA00004"), "reconcile: two tiles register");
             harness.tiles.records.push_back(
                 {"PPSA00003", "PPSA98515", "/mnt/usb0/eden/roms/C.pkg", "ps4"});
             harness.tiles.records.push_back(
                 {"PPSA00004", "PPSA98515", "/mnt/usb0/eden/roms/D.pkg", "ps4"});
         }},
        {59000, [] {
             Expect(Visible("1", "PPSA00003") == 1 && Visible("2", "PPSA00003") == 1,
                    "reconcile: a new tile starts visible for every user");
         }},
        {60500, [] {
             Expect(Visible("1", "PPSA00003") == 0 && Visible("2", "PPSA00003") == 0,
                    "reconcile: the next tick hides the new tile for each user the matrix hides it from");
             Expect(Visible("1", "PPSA00004") == 1 && Visible("2", "PPSA00004") == 1,
                    "reconcile: a tile the matrix does not list stays visible");
             Expect(!Contains(ApplyLog(), "PPSA00004"), "reconcile: a tile the matrix does not list is not planned");
         }},
        {120500, [] {
             Expect(Visible("1", "PPSA00001") == 0, "reconcile: the tick corrects a row changed by hand");
         }},
        {241500, [] {
             Expect(Visible("1", "PPSA00001") == 1,
                    "reconcile: after three writes in a row the ledger holds the row");
         }},
        {481500, [] { Expect(Visible("1", "PPSA00001") == 1, "reconcile: the held row is not written"); }},
        {540500, [] {
             Expect(Visible("1", "PPSA00001") == 0, "reconcile: the hold ends after the hold time");
         }},
        {1500500, [] {
             Expect(Visible("1", "PPSA00001") == 1,
                    "reconcile: after kMaxStrikes strikes the ledger stops writing the row");
         }},
    };
    // The steps run before the writer, so a step sees the rows the last tick left.
    harness.clock.hook = [&](std::int64_t now_ms) {
        RunSteps(steps, now_ms);
        if (AllDone(steps)) StopLoop();
        const std::int64_t minute = now_ms / kMinute;
        if (minute >= 1 && minute <= 24 && minute != last_reset_minute && now_ms % kMinute >= 1000) {
            last_reset_minute = minute;
            SetVisible("1", "PPSA00001", 1);
        }
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    Expect(AllDone(steps), "reconcile: the loop runs until every step is checked");
    Expect(result.ticks > 0, "reconcile: the loop runs reconcile ticks");
    Expect(result.conflicts == 1, "reconcile: the ledger reports one persistent conflict");
    Expect(Contains(ApplyLog(), "TILE_FILTER watch tick"), "reconcile: each tick prints a watch line");
    Expect(result.stopped_by_sentinel && result.exit_code == 0, "reconcile: the sentinel stops the loop");
}

// A new matrix revision ends the hold before the hold time.
void CheckRevisionEndsHold() {
    Expect(ResetFixture(), "revision: fixture database is created");
    Harness harness(true);
    harness.stub.script = [&harness](int request) {
        if (request == 1) return Answer(200, kMatrixRevision1, "\"rev-1\"");
        if (harness.clock.now_ms >= 300000) return Answer(200, kMatrixRevision2, "\"rev-2\"");
        return Answer(304);
    };
    std::int64_t last_reset_minute = 0;
    std::vector<Step> steps = {
        {290000, [] { Expect(Visible("1", "PPSA00001") == 1, "revision: the row is held"); }},
        {420000, [] {
             Expect(Visible("2", "PPSA00002") == 0, "revision: revision 2 is applied");
             Expect(Visible("1", "PPSA00001") == 0, "revision: a new revision ends the hold");
         }},
    };
    // The steps run before the writer, so a step sees the rows the last tick left.
    harness.clock.hook = [&](std::int64_t now_ms) {
        RunSteps(steps, now_ms);
        if (AllDone(steps)) StopLoop();
        const std::int64_t minute = now_ms / kMinute;
        if (minute >= 1 && minute <= 4 && minute != last_reset_minute && now_ms % kMinute >= 1000) {
            last_reset_minute = minute;
            SetVisible("1", "PPSA00001", 1);
        }
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    Expect(AllDone(steps) && result.stopped_by_sentinel, "revision: the loop runs until every step is checked");
}

// The sentinel present at start stops the loop before the first fetch.
void CheckSentinelAtStart() {
    Expect(ResetFixture(), "sentinel: fixture database is created");
    Expect(StopLoop(), "sentinel: the sentinel is created");
    Harness harness(true);
    harness.stub.script = [](int) { return Answer(200, kMatrixRevision1); };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    Expect(harness.stub.request_ms.empty(), "sentinel: no fetch runs");
    Expect(result.syncs == 0 && result.ticks == 0, "sentinel: no step runs");
    Expect(result.stopped_by_sentinel && result.exit_code == 0, "sentinel: the loop exits 0");
    Expect(Contains(ApplyLog(), "TILE_FILTER watch result=stopped_by_sentinel"),
           "sentinel: the loop exits with a log line");
    Expect(Visible("1", "PPSA00001") == 1, "sentinel: the database is unchanged");
}

// Review of #241: a 429 or 503 with Retry-After: 0, or with an HTTP date in the past, must not make
// the loop fetch again at once. A throttled answer waits at least the normal poll delay.
void CheckThrottleFloor() {
    Expect(ResetFixture(), "throttle floor: fixture database is created");
    Harness harness(false);
    constexpr std::size_t kRequests = 6;
    harness.stub.script = [](int request) {
        if (static_cast<std::size_t>(request) >= kRequests) StopLoop();
        if (request == 1) return Answer(200, kMatrixRevision1, "\"rev-1\"");
        TF::TransportResponse throttled = Answer(request % 2 == 0 ? 429 : 503);
        throttled.retry_after = request <= 3 ? "0" : "Thu, 01 Jan 1970 00:00:00 GMT";
        return throttled;
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    const std::vector<std::int64_t>& at = harness.stub.request_ms;
    Expect(result.stopped_by_sentinel && at.size() == kRequests,
           "throttle floor: the loop stops after the scripted requests");
    bool floor_ok = at.size() == kRequests;
    for (std::size_t i = 3; i < at.size(); ++i)
        if (at[i] - at[i - 1] < VP::PollDelayMs(-VP::kJitterPermille)) floor_ok = false;
    Expect(floor_ok, "throttle floor: Retry-After 0 or a past date waits at least the poll delay");
}

// Review of #241: a sync step and a reconcile tick that write in the same wall-clock second keep
// two operation IDs, so restore-all undoes every batch of the loop.
void CheckOperationIdsUnique() {
    Expect(ResetFixture(), "operation id: fixture database is created");
    Harness harness(true);
    // Every batch of this scenario runs in the same wall-clock second.
    harness.context.sync.now_unix = []() -> std::int64_t { return kEpoch; };
    harness.stub.script = [](int request) {
        if (request == 1) return Answer(200, kMatrixRevision1, "\"rev-1\"");
        if (request == 2) return Answer(200, kMatrixRevision2, "\"rev-2\"");
        return Answer(304);
    };
    harness.clock.hook = [&harness](std::int64_t now_ms) {
        if (now_ms >= 30000 && harness.tiles.records.size() == 2) {
            Register("PPSA00003");
            harness.tiles.records.push_back(
                {"PPSA00003", "PPSA98515", "/mnt/usb0/eden/roms/C.pkg", "ps4"});
        }
        if (now_ms >= 130000) StopLoop();
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    Expect(result.stopped_by_sentinel, "operation id: the sentinel stops the loop");
    Expect(Visible("1", "PPSA00001") == 0 && Visible("2", "PPSA00002") == 0 &&
               Visible("1", "PPSA00003") == 0 && Visible("2", "PPSA00003") == 0,
           "operation id: the loop hides the rows of both revisions and the new tile");
    std::vector<std::string> operations;
    const std::string index = ReadText(kDirectory + "/" + TF::kApplyIndexFile);
    for (std::size_t start = 0; start < index.size();) {
        const std::size_t end = index.find('\n', start);
        operations.push_back(
            index.substr(start, end == std::string::npos ? std::string::npos : end - start));
        start = end == std::string::npos ? index.size() : end + 1;
    }
    bool unique = operations.size() >= 2;
    for (std::size_t i = 0; i < operations.size(); ++i)
        for (std::size_t j = i + 1; j < operations.size(); ++j)
            if (operations[i] == operations[j]) unique = false;
    Expect(unique, "operation id: each batch of the loop has its own operation ID");
    Expect(TF::RunRestoreAll(harness.context.sync.options) == 0, "operation id: restore-all exits 0");
    bool restored = true;
    for (const char* user : {"1", "2"})
        for (const char* title : {"PPSA00001", "PPSA00002", "PPSA00003"})
            if (Visible(user, title) != 1) restored = false;
    Expect(restored, "operation id: restore-all undoes the rows of every batch");
}

// Issue #252: the loop calls on_good_apply after an apply that exits 0, and not before. A fetch that fails
// with no cache applies nothing, so the callback waits for the first good apply.
void CheckGoodApplyCallback() {
    Expect(ResetFixture(), "good apply: fixture database is created");
    Harness harness(false);
    int calls = 0;
    std::size_t requests_at_first_call = 0;
    harness.context.on_good_apply = [&harness, &calls, &requests_at_first_call]() {
        if (calls++ == 0) requests_at_first_call = harness.stub.request_ms.size();
    };
    harness.stub.script = [](int request) {
        if (request >= 3) StopLoop();
        if (request == 1) return NetworkLost();
        return Answer(200, kMatrixRevision1, "\"rev-1\"");
    };
    const TF::WatchResult result = TF::RunWatch(harness.context);
    Expect(result.stopped_by_sentinel, "good apply: the sentinel stops the loop");
    Expect(calls >= 1, "good apply: the loop reports a good apply");
    Expect(requests_at_first_call == 2, "good apply: a failed fetch with no cache is not a good apply");
}

} // namespace

int main() {
    mkdir(kDirectory.c_str(), 0777);
    CheckPollSchedule();
    CheckEditAfterOutage();
    CheckReconcile();
    CheckRevisionEndsHold();
    CheckSentinelAtStart();
    CheckThrottleFloor();
    CheckOperationIdsUnique();
    CheckGoodApplyCallback();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
