// SPDX-License-Identifier: GPL-3.0-or-later
// SQLite adapter of the single-tile visibility write and its restore (spec #195, issue #208).
#include "single_write.h"
#include "switch.h"
#include "../visibility_scan.h"
#include "../visibility_write.h"
#include "../visibility_measure.h"
#include <sqlite3.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace Eden::TileFilter {
namespace {

namespace VW = Eden::VisibilityWrite;
namespace VM = Eden::VisibilityMeasure;

constexpr int kBusyTimeoutMs = 5000;
constexpr int kBackupPagesPerStep = 256;
constexpr int kBackupMaxBusySteps = 150;
constexpr int kBackupBusySleepMs = 100;

// Set once a detached measure run points stdout at the measure log, so its lines are not written twice.
bool g_stdout_is_log = false;

std::string DirectoryOf(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string::npos)
        return ".";
    return path.substr(0, slash == 0 ? 1 : slash);
}

std::string JournalPath(const std::string& output_dir) {
    return output_dir + "/" + kWriteJournalFile;
}

bool FsyncPath(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

bool WriteDurable(const std::string& path, const std::string& text) {
    const std::string temporary = path + ".tmp";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return false;
    std::size_t written = 0;
    bool ok = true;
    while (ok && written < text.size()) {
        const ssize_t count = write(fd, text.data() + written, text.size() - written);
        if (count <= 0)
            ok = false;
        else
            written += static_cast<std::size_t>(count);
    }
    ok = (fsync(fd) == 0) && ok;
    ok = (close(fd) == 0) && ok;
    if (!ok || std::rename(temporary.c_str(), path.c_str()) != 0) {
        std::remove(temporary.c_str());
        return false;
    }
    return FsyncPath(DirectoryOf(path));
}

bool ReadFile(const std::string& path, std::string& text) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        return false;
    char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof buffer, file)) > 0)
        text.append(buffer, count);
    std::fclose(file);
    return true;
}

void AppendLogTo(const std::string& output_dir, const char* file_name,
                 const std::vector<std::string>& lines) {
    if (!g_stdout_is_log) {
        for (const std::string& line : lines)
            std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    }
    std::FILE* file = std::fopen((output_dir + "/" + file_name).c_str(), "ab");
    if (file == nullptr)
        return;
    for (const std::string& line : lines)
        std::fprintf(file, "%s\n", line.c_str());
    std::fclose(file);
}

void AppendLog(const std::string& output_dir, const std::vector<std::string>& lines) {
    AppendLogTo(output_dir, kWriteLogFile, lines);
}

const char* ResultName(VW::Result result) {
    switch (result) {
    case VW::Result::ok:
        return "ok";
    case VW::Result::precondition_failed:
        return "precondition_failed";
    case VW::Result::snapshot_failed:
        return "snapshot_failed";
    case VW::Result::journal_failed:
        return "journal_failed";
    case VW::Result::transaction_failed:
        return "transaction_failed";
    case VW::Result::rows_changed_mismatch:
        return "rows_changed_mismatch";
    case VW::Result::commit_failed:
        return "commit_failed";
    case VW::Result::verify_failed:
        return "verify_failed";
    case VW::Result::retire_failed:
        return "retire_failed";
    case VW::Result::database_replaced:
        return "database_replaced";
    }
    return "unknown";
}

const char* TargetErrorName(VW::TargetError error) {
    switch (error) {
    case VW::TargetError::none:
        return "none";
    case VW::TargetError::bad_suffix:
        return "bad_suffix";
    case VW::TargetError::bad_title:
        return "bad_title";
    case VW::TargetError::protected_title:
        return "protected_title";
    }
    return "unknown";
}

bool ExecOk(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool IntegrityOk(sqlite3* db) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &statement, nullptr) != SQLITE_OK) {
        sqlite3_finalize(statement);
        return false;
    }
    const int rc = sqlite3_step(statement);
    const unsigned char* text = rc == SQLITE_ROW ? sqlite3_column_text(statement, 0) : nullptr;
    const bool ok = text != nullptr && std::string(reinterpret_cast<const char*>(text)) == "ok";
    sqlite3_finalize(statement);
    return ok;
}

bool CopyDatabase(sqlite3* source, sqlite3* destination) {
    sqlite3_backup* backup = sqlite3_backup_init(destination, "main", source, "main");
    if (backup == nullptr)
        return false;
    int rc = SQLITE_OK;
    int busy_steps = 0;
    do {
        rc = sqlite3_backup_step(backup, kBackupPagesPerStep);
        if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
            if (++busy_steps > kBackupMaxBusySteps)
                break;
            sqlite3_sleep(kBackupBusySleepMs);
            rc = SQLITE_OK;
        }
    } while (rc == SQLITE_OK);
    const int finish = sqlite3_backup_finish(backup);
    return rc == SQLITE_DONE && finish == SQLITE_OK;
}

class SqliteStore final : public VW::Store {
public:
    SqliteStore(std::string database, std::string output_dir, bool retire_journal, bool report_identity)
        : database_(std::move(database)), output_dir_(std::move(output_dir)),
          retire_journal_(retire_journal), report_identity_(report_identity) {}

    ~SqliteStore() override {
        if (db_ != nullptr)
            sqlite3_close(db_);
    }

    bool Open() {
        if (sqlite3_open_v2(database_.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
            return false;
        sqlite3_busy_timeout(db_, kBusyTimeoutMs);
        return true;
    }

    bool Snapshot(std::string& snapshot_path) override {
        snapshot_path = output_dir_ + "/" + kWriteSnapshotPrefix +
                        std::to_string(static_cast<long long>(std::time(nullptr))) + ".db";
        const std::string temporary = snapshot_path + ".tmp";
        std::remove(temporary.c_str());
        sqlite3* copy = nullptr;
        if (sqlite3_open_v2(temporary.c_str(), &copy, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                            nullptr) != SQLITE_OK) {
            sqlite3_close(copy);
            return false;
        }
        bool ok = CopyDatabase(db_, copy) && ExecOk(copy, "PRAGMA journal_mode=DELETE") &&
                  IntegrityOk(copy);
        ok = (sqlite3_close(copy) == SQLITE_OK) && ok;
        ok = ok && FsyncPath(temporary) && std::rename(temporary.c_str(), snapshot_path.c_str()) == 0 &&
             FsyncPath(output_dir_);
        if (!ok) {
            std::remove(temporary.c_str());
            return false;
        }
        return true;
    }

    bool ReadRows(const VW::Target& target, std::vector<int>& visible_values) override {
        visible_values.clear();
        const std::string sql = VW::SelectSql(target);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            sqlite3_finalize(statement);
            return false;
        }
        sqlite3_bind_text(statement, 1, target.title_id.c_str(), -1, SQLITE_TRANSIENT);
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(statement)) == SQLITE_ROW)
            visible_values.push_back(sqlite3_column_type(statement, 0) == SQLITE_NULL
                                         ? -1
                                         : sqlite3_column_int(statement, 0));
        sqlite3_finalize(statement);
        return rc == SQLITE_DONE;
    }

    bool WriteJournal(const VW::Journal& journal) override {
        return WriteDurable(JournalPath(output_dir_), VW::SerializeJournal(journal));
    }

    bool Begin() override { return ExecOk(db_, "BEGIN IMMEDIATE"); }

    bool UpdateVisible(const VW::Target& target, int new_value, int expected_value,
                       int& changed) override {
        const std::string sql = VW::UpdateSql(target);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            sqlite3_finalize(statement);
            return false;
        }
        sqlite3_bind_int(statement, 1, new_value);
        sqlite3_bind_text(statement, 2, target.title_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 3, expected_value);
        const bool ok = sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_finalize(statement);
        changed = sqlite3_changes(db_);
        return ok;
    }

    bool Commit() override { return ExecOk(db_, "COMMIT"); }

    void Rollback() override { ExecOk(db_, "ROLLBACK"); }

    bool RetireJournal() override {
        if (!retire_journal_)
            return true;
        const std::string journal = JournalPath(output_dir_);
        return std::rename(journal.c_str(), (journal + ".retired").c_str()) == 0 &&
               FsyncPath(output_dir_);
    }

    std::string Identity() override {
        if (!report_identity_) return {};
        struct stat info {};
        if (stat(database_.c_str(), &info) != 0) return "unavailable";
        return std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino);
    }

private:
    sqlite3* db_ = nullptr;
    std::string database_;
    std::string output_dir_;
    bool retire_journal_;
    bool report_identity_;
};

// Reads with no busy wait, so every lock held by another writer shows as a result code.
class MeasureProbe final {
public:
    explicit MeasureProbe(std::string database) : database_(std::move(database)) {}

    ~MeasureProbe() {
        if (db_ != nullptr)
            sqlite3_close(db_);
    }

    bool Open() {
        if (sqlite3_open_v2(database_.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
            return false;
        sqlite3_busy_timeout(db_, 0);
        return true;
    }

    VM::Reading ReadVisible(const VW::Target& target) {
        VM::Reading reading;
        const std::string sql = VW::SelectSql(target);
        sqlite3_stmt* statement = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr);
        if (rc != SQLITE_OK) {
            sqlite3_finalize(statement);
            reading.code = rc;
            return reading;
        }
        sqlite3_bind_text(statement, 1, target.title_id.c_str(), -1, SQLITE_TRANSIENT);
        std::vector<int> values;
        while ((rc = sqlite3_step(statement)) == SQLITE_ROW)
            values.push_back(sqlite3_column_type(statement, 0) == SQLITE_NULL
                                 ? -1
                                 : sqlite3_column_int(statement, 0));
        sqlite3_finalize(statement);
        reading.code = rc == SQLITE_DONE ? SQLITE_OK : rc;
        if (reading.code == SQLITE_OK && values.size() == 1)
            reading.visible = values[0];
        return reading;
    }

    int ProbeWriteLock() {
        const int rc = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (rc == SQLITE_OK)
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return rc;
    }

private:
    sqlite3* db_ = nullptr;
    std::string database_;
};

std::string DescribeFile(const char* label, const std::string& path) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0)
        return std::string(label) + "=absent";
    return std::string(label) + "=" + std::to_string(static_cast<long long>(info.st_size)) + "@" +
           std::to_string(static_cast<long long>(info.st_mtime));
}

std::string WriterStamp(const std::string& database) {
    return DescribeFile("app_db", database) + " " + DescribeFile("journal", database + "-journal") +
           " " + DescribeFile("wal", database + "-wal");
}

long long WallClockMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// The parent exits 0 at once. The child returns in a new session with stdout and stderr in the measure log.
bool DetachToLog(const std::string& output_dir) {
    const std::string log_path = output_dir + "/" + kMeasureLogFile;
    const int probe = open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (probe < 0)
        return false;
    close(probe);
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t child = fork();
    if (child < 0)
        return false;
    if (child > 0)
        _exit(0);
    setsid();
    const int log = open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    const int null = open("/dev/null", O_RDONLY);
    if (log < 0 || null < 0)
        _exit(1);
    dup2(null, STDIN_FILENO);
    dup2(log, STDOUT_FILENO);
    dup2(log, STDERR_FILENO);
    close(null);
    close(log);
    g_stdout_is_log = true;
    return true;
}

std::string ReportFields(const VW::Report& report, const std::string& journal_path) {
    return " old_visible=" + std::to_string(report.old_visible) +
           " read_back=" + std::to_string(report.read_back) +
           " noop=" + (report.noop ? "yes" : "no") + " snapshot=" + report.snapshot +
           " journal=" + journal_path;
}

} // namespace

int RunSingleTileWrite(const SingleWriteOptions& options) {
    VW::Target target;
    const VW::TargetError error =
        VW::ValidateTarget(options.suffix, options.title_id, target);
    if (error != VW::TargetError::none) {
        std::fprintf(stderr, "tile-filter: visibility write refused: %s\n", TargetErrorName(error));
        return 2;
    }
    mkdir(options.output_dir.c_str(), 0777);
    std::vector<std::string> lines;
    lines.push_back("TILE_FILTER write mode=single-tile database=" + options.database_path +
                    " table=" + target.table + " title_id=" + target.title_id +
                    " new_visible=" + std::to_string(VW::kHidden));
    SqliteStore store(options.database_path, options.output_dir, false,
                      Eden::VisibilityScan::SwitchEnabled(std::getenv(VW::kIdentitySwitch)));
    if (!store.Open()) {
        lines.push_back("TILE_FILTER write result=open_failed");
        AppendLog(options.output_dir, lines);
        return 1;
    }
    const VW::Report report = VW::SingleTileWrite(store, options.database_path, target);
    lines.push_back(std::string("TILE_FILTER write result=") + ResultName(report.result) +
                    ReportFields(report, JournalPath(options.output_dir)));
    AppendLog(options.output_dir, lines);
    return report.result == VW::Result::ok ? 0 : 1;
}

int RunRestore(const std::string& output_dir) {
    std::string text;
    VW::Journal journal;
    if (!ReadFile(JournalPath(output_dir), text) || !VW::ParseJournal(text, journal)) {
        std::fprintf(stderr, "tile-filter: restore refused: no valid journal in %s\n",
                     output_dir.c_str());
        return 1;
    }
    std::vector<std::string> lines;
    lines.push_back("TILE_FILTER restore mode=single-tile database=" + journal.database +
                    " table=" + journal.target.table + " title_id=" + journal.target.title_id +
                    " old_visible=" + std::to_string(journal.old_visible));
    const bool retire_journal = Eden::VisibilityScan::SwitchEnabled(std::getenv(VW::kRetireSwitch));
    SqliteStore store(journal.database, output_dir, retire_journal, true);
    if (!store.Open()) {
        lines.push_back("TILE_FILTER restore result=open_failed");
        AppendLog(output_dir, lines);
        return 1;
    }
    const VW::Report report = VW::RestoreFromJournal(store, journal);
    lines.push_back(std::string("TILE_FILTER restore result=") + ResultName(report.result) +
                    ReportFields(report, JournalPath(output_dir)));
    AppendLog(output_dir, lines);
    return report.result == VW::Result::ok ? 0 : 1;
}

namespace {

int MeasureRun(const SingleWriteOptions& options, const VW::Target& target,
               const std::string& case_label, int delay_s) {
    if (delay_s > 0)
        sqlite3_sleep(delay_s * 1000);
    MeasureProbe probe(options.database_path);
    if (!probe.Open()) {
        AppendLogTo(options.output_dir, kMeasureLogFile, {"TILE_FILTER measure result=open_failed"});
        return 1;
    }
    const VM::Reading start = probe.ReadVisible(target);
    const std::string head = "TILE_FILTER measure case=" + case_label + " table=" + target.table +
                             " title_id=" + target.title_id +
                             " start_visible=" + std::to_string(start.visible);
    if (start.code != SQLITE_OK || start.visible != VW::kVisible) {
        AppendLogTo(options.output_dir, kMeasureLogFile,
                    {head, "TILE_FILTER measure result=precondition_failed"});
        return 1;
    }
    AppendLogTo(options.output_dir, kMeasureLogFile, {head});
    if (RunSingleTileWrite(options) != 0) {
        AppendLogTo(options.output_dir, kMeasureLogFile,
                    {"TILE_FILTER measure result=write_failed restore=run the restore ELF by hand"});
        return 1;
    }
    VM::Tally tally;
    const int samples = static_cast<int>(VM::kWindowMs / VM::kIntervalMs);
    for (int i = 0; i < samples; ++i) {
        const long long at_ms = WallClockMs();
        AppendLogTo(options.output_dir, kMeasureLogFile, tally.OnRead(at_ms, probe.ReadVisible(target)));
        AppendLogTo(options.output_dir, kMeasureLogFile,
                    tally.OnStamp(at_ms, WriterStamp(options.database_path)));
        if (i % VM::kLockProbeEvery == 0)
            AppendLogTo(options.output_dir, kMeasureLogFile, tally.OnLock(at_ms, probe.ProbeWriteLock()));
        sqlite3_sleep(static_cast<int>(VM::kIntervalMs));
    }
    const int restore_rc = RunRestore(options.output_dir);
    const VM::Reading restored = probe.ReadVisible(target);
    const bool ok = restore_rc == 0 && restored.code == SQLITE_OK && restored.visible == VW::kVisible;
    AppendLogTo(options.output_dir, kMeasureLogFile,
                {"TILE_FILTER measure restored visible=" + std::to_string(restored.visible) +
                     " code=" + std::to_string(restored.code),
                 tally.Summary(WallClockMs()),
                 std::string("TILE_FILTER measure result=") + (ok ? "ok" : "restore_failed")});
    return ok ? 0 : 1;
}

} // namespace

int RunMeasure(const SingleWriteOptions& options, const std::string& case_label,
               const std::string& delay_value, bool detach) {
    VW::Target target;
    const VW::TargetError error = VW::ValidateTarget(options.suffix, options.title_id, target);
    if (error != VW::TargetError::none) {
        std::fprintf(stderr, "tile-filter: visibility measure refused: %s\n", TargetErrorName(error));
        return 2;
    }
    if (!VM::ValidCaseLabel(case_label)) {
        std::fprintf(stderr, "tile-filter: visibility measure refused: bad case label\n");
        return 2;
    }
    mkdir(options.output_dir.c_str(), 0777);
    int delay_s = 0;
    if (!VM::ParseDelaySeconds(delay_value, delay_s)) {
        std::fprintf(stderr, "tile-filter: visibility measure refused: bad delay\n");
        AppendLogTo(options.output_dir, kMeasureLogFile, {"TILE_FILTER measure result=refused_delay"});
        return 2;
    }
    if (!detach)
        return MeasureRun(options, target, case_label, delay_s);
    if (!DetachToLog(options.output_dir)) {
        std::fprintf(stderr, "tile-filter: visibility measure refused: cannot detach\n");
        return 1;
    }
    AppendLogTo(options.output_dir, kMeasureLogFile,
                {"TILE_FILTER measure pid=" + std::to_string(static_cast<long long>(getpid()))});
    const int rc = MeasureRun(options, target, case_label, delay_s);
    AppendLogTo(options.output_dir, kMeasureLogFile,
                {"TILE_FILTER measure exit=" + std::to_string(rc)});
    return rc;
}

} // namespace Eden::TileFilter
