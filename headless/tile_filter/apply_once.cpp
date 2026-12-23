// SPDX-License-Identifier: GPL-3.0-or-later
#include "apply_once.h"
#include "plan_inputs.h"
#include "tile_files.h"
#include "../visibility_apply.h"

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Eden::TileFilter {
namespace {

namespace VA = Eden::VisibilityApply;
namespace VW = Eden::VisibilityWrite;

constexpr int kBusyTimeoutMs = 5000;
constexpr int kLockPollMs = 50;
// The console has no statfs, so free space reads as ample. The snapshot write still fails on a full disk.
constexpr std::uint64_t kUnknownFreeBytes = std::uint64_t{1} << 40;

std::string Join(const std::string& directory, const char* name) {
    return directory + "/" + name;
}

bool FileExists(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0;
}

void Report(const ApplyOptions& options, const std::vector<std::string>& lines) {
    for (const std::string& line : lines)
        std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    std::FILE* file = std::fopen(Join(options.output_dir, kApplyLogFile).c_str(), "ab");
    if (file == nullptr)
        return;
    for (const std::string& line : lines)
        std::fprintf(file, "%s\n", line.c_str());
    std::fclose(file);
}

bool AppendIndex(const std::string& directory, const std::string& operation) {
    std::string index;
    ReadText(Join(directory, kApplyIndexFile), index);
    return WriteDurable(Join(directory, kApplyIndexFile), index + operation + "\n");
}

const char* ResultName(VA::Result result) {
    switch (result) {
    case VA::Result::ok: return "ok";
    case VA::Result::disabled: return "disabled";
    case VA::Result::stopped_by_sentinel: return "stopped_by_sentinel";
    case VA::Result::lock_timeout: return "lock_timeout";
    case VA::Result::observe_failed: return "observe_failed";
    case VA::Result::conflict: return "conflict";
    case VA::Result::no_space: return "no_space";
    case VA::Result::cache_failed: return "cache_failed";
    case VA::Result::snapshot_failed: return "snapshot_failed";
    case VA::Result::journal_failed: return "journal_failed";
    case VA::Result::transaction_failed: return "transaction_failed";
    case VA::Result::revalidate_failed: return "revalidate_failed";
    case VA::Result::rows_changed_mismatch: return "rows_changed_mismatch";
    case VA::Result::commit_failed: return "commit_failed";
    case VA::Result::verify_failed: return "verify_failed";
    case VA::Result::journal_mode_changed: return "journal_mode_changed";
    case VA::Result::database_replaced: return "database_replaced";
    case VA::Result::ledger_failed: return "ledger_failed";
    case VA::Result::no_row_applied: return "no_row_applied";
    }
    return "unknown";
}

class ApplyStore final : public VA::Store {
public:
    ApplyStore(std::string database, std::string output_dir, std::string cache_path, bool ownership = false,
               bool protected_follow = false)
        : database_(std::move(database)), output_dir_(std::move(output_dir)),
          cache_path_(std::move(cache_path)), ownership_(ownership), protected_follow_(protected_follow) {}

    ~ApplyStore() override {
        ReleaseLock();
        if (db_ != nullptr)
            sqlite3_close(db_);
    }

    ApplyStore(const ApplyStore&) = delete;
    ApplyStore& operator=(const ApplyStore&) = delete;

    bool Open() {
        if (sqlite3_open_v2(database_.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
            return false;
        sqlite3_busy_timeout(db_, kBusyTimeoutMs);
        return true;
    }

    // The POSIX record lock releases when the file closes, so a process that exits frees it.
    bool AcquireLock(int timeout_ms) override {
        lock_fd_ = open(Join(output_dir_, kApplyLockFile).c_str(), O_RDWR | O_CREAT, 0644);
        if (lock_fd_ < 0)
            return false;
        int waited_ms = 0;
        for (;;) {
            struct flock lock {};
            lock.l_type = F_WRLCK;
            lock.l_whence = SEEK_SET;
            if (fcntl(lock_fd_, F_SETLK, &lock) == 0) {
                LoadOwned();
                return true;
            }
            if ((errno != EAGAIN && errno != EACCES) || waited_ms >= timeout_ms)
                break;
            sqlite3_sleep(kLockPollMs);
            waited_ms += kLockPollMs;
        }
        close(lock_fd_);
        lock_fd_ = -1;
        return false;
    }

    void ReleaseLock() override {
        if (lock_fd_ < 0)
            return;
        close(lock_fd_);
        lock_fd_ = -1;
    }

    bool SentinelPresent() override { return FileExists(Join(output_dir_, kApplySentinelFile)); }

    bool ReadSpace(std::uint64_t& free_bytes, std::uint64_t& database_bytes) override {
        struct stat info {};
        if (stat(database_.c_str(), &info) != 0)
            return false;
        free_bytes = kUnknownFreeBytes;
        database_bytes = static_cast<std::uint64_t>(info.st_size);
        return true;
    }

    bool JournalMode(std::string& mode) override {
        sqlite3_stmt* statement = nullptr;
        bool ok = sqlite3_prepare_v2(db_, "PRAGMA journal_mode", -1, &statement, nullptr) == SQLITE_OK &&
                  sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_text(statement, 0) != nullptr;
        if (ok)
            mode = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        sqlite3_finalize(statement);
        return ok;
    }

    // An invalid target is left to the planner, which reports it as a conflict. An allowlisted ID (issue
    // #243) comes only from a catalog parsed with EDEN_VISIBILITY_ALLOWLIST on, or from a batch record.
    // The protected app (issue #255) reaches the store only with EDEN_VISIBILITY_PROTECTED_FOLLOW on.
    bool Observe(const std::string& suffix, const std::string& title_id, VA::Observed& observed) override {
        VW::Target target;
        if (VW::ValidateTarget(suffix, title_id, target, true, protected_follow_) != VW::TargetError::none)
            return true;
        const std::string sql = VW::SelectSql(target);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            sqlite3_finalize(statement);
            return false;
        }
        sqlite3_bind_text(statement, 1, title_id.c_str(), -1, SQLITE_TRANSIENT);
        std::vector<int> values;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(statement)) == SQLITE_ROW)
            values.push_back(sqlite3_column_type(statement, 0) == SQLITE_NULL
                                 ? -1
                                 : sqlite3_column_int(statement, 0));
        sqlite3_finalize(statement);
        if (rc != SQLITE_DONE)
            return false;
        observed.rows = static_cast<int>(values.size());
        observed.visible = values.size() == 1 ? values[0] : -1;
        observed.owned = ownership_ && VA::IsOwned(owned_, target.suffix, target.title_id, observed.rows,
                                                   observed.visible);
        return true;
    }

    bool WriteCache(const std::string& csv) override { return WriteDurable(cache_path_, csv); }

    bool Snapshot(std::string& snapshot_path) override {
        snapshot_path = output_dir_ + "/" + kApplySnapshotPrefix +
                        std::to_string(static_cast<long long>(std::time(nullptr))) + ".db";
        return WriteSnapshot(db_, snapshot_path);
    }

    bool WriteJournal(const VA::BatchJournal& journal) override {
        const std::string text = VA::SerializeBatch(journal);
        return WriteDurable(Join(output_dir_, kApplyRecordFile), text) &&
               WriteDurable(output_dir_ + "/" + kApplyRecordPrefix + journal.operation + ".txt", text) &&
               AppendIndex(output_dir_, journal.operation);
    }

    bool Begin() override { return ExecOk(db_, "BEGIN IMMEDIATE"); }

    bool UpdateVisible(const VA::Change& change, int& changed) override {
        VW::Target target;
        if (VW::ValidateTarget(change.suffix, change.title_id, target, true, protected_follow_) !=
            VW::TargetError::none)
            return false;
        const std::string sql = VW::UpdateSql(target);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            sqlite3_finalize(statement);
            return false;
        }
        sqlite3_bind_int(statement, 1, change.to);
        sqlite3_bind_text(statement, 2, target.title_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 3, change.from);
        const bool ok = sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_finalize(statement);
        changed = sqlite3_changes(db_);
        return ok;
    }

    bool Commit() override { return ExecOk(db_, "COMMIT"); }

    void Rollback() override { ExecOk(db_, "ROLLBACK"); }

    std::string Identity() override { return FileIdentity(database_); }

    // Written with the same durability as the recovery record. A corrupt ledger was read as empty, so
    // this write replaces it with the rows of this batch.
    bool UpdateOwned(const std::vector<VA::Change>& changes, bool restore) override {
        if (!ownership_)
            return true;
        VA::RecordOwned(owned_, changes, restore);
        return WriteDurable(Join(output_dir_, kApplyOwnedFile), VA::SerializeOwned(owned_));
    }

    bool ListTitles(const std::string& suffix, std::vector<std::string>& titles) override {
        return ListTitleRows(db_, suffix, titles);
    }

    // off, unread (the lock was not taken), missing, ok or corrupt.
    const char* OwnershipState() const { return ownership_ ? owned_state_ : "off"; }

private:
    // Read under the lock. A missing or corrupt ledger counts as empty.
    void LoadOwned() {
        owned_.clear();
        if (!ownership_)
            return;
        std::string text;
        if (!ReadText(Join(output_dir_, kApplyOwnedFile), text))
            owned_state_ = "missing";
        else
            owned_state_ = VA::ParseOwned(text, owned_, protected_follow_) ? "ok" : "corrupt";
    }

    std::string database_;
    std::string output_dir_;
    std::string cache_path_;
    bool ownership_ = false;
    bool protected_follow_ = false;
    VA::OwnedRows owned_;
    const char* owned_state_ = "unread";
    sqlite3* db_ = nullptr;
    int lock_fd_ = -1;
};

// The field appended to the apply result line with EDEN_VISIBILITY_PROTECTED_FOLLOW on (issue #255):
// the protected apps that the all-users guard kept visible, or none. Off, the line is unchanged.
std::string ProtectedField(const ApplyOptions& options, const VA::BatchReport& report) {
    if (!options.protected_follow)
        return {};
    std::string refused;
    for (const std::string& title : report.protected_refused)
        refused += (refused.empty() ? "" : ",") + title;
    return " protected_refused=" + (refused.empty() ? std::string("none") : refused);
}

// Runs the batch on the export in csv, or on the export file at options.matrix_path when csv is null.
int ApplyExport(const ApplyOptions& options, const std::string* csv_text,
                const VisibilityPlan::Mapping& mapping, const std::vector<std::string>& users,
                VA::Gate* gate) {
    std::vector<std::string> lines;
    lines.push_back("TILE_FILTER apply operation=" + options.operation +
                    " database=" + options.database_path);
    ApplyStore store(options.database_path, options.output_dir, options.cache_path, options.ownership,
                     options.protected_follow);
    if (store.SentinelPresent()) {
        lines.push_back("TILE_FILTER apply result=stopped_by_sentinel");
        Report(options, lines);
        return 1;
    }
    std::string csv;
    if (csv_text != nullptr) {
        csv = *csv_text;
    } else if (!ReadText(options.matrix_path, csv)) {
        lines.push_back("TILE_FILTER apply result=matrix_unreadable");
        Report(options, lines);
        return 1;
    }
    std::string cached_text;
    VisibilityMatrix::Result cached{};
    if (ReadText(options.cache_path, cached_text))
        cached = VisibilityMatrix::Parse(cached_text);
    if (!store.Open()) {
        lines.push_back("TILE_FILTER apply result=open_failed");
        Report(options, lines);
        return 1;
    }
    const VA::OnceReport report =
        VA::ApplyOnce(store, csv, cached.ok ? &cached.matrix : nullptr, mapping, users,
                      options.database_path, options.operation, true, gate, options.unlisted_users,
                      options.protected_follow, options.skip_row_count);
    if (report.error != VisibilityMatrix::Error::none) {
        lines.push_back(std::string("TILE_FILTER apply result=rejected error=") +
                        VisibilityMatrix::ErrorName(report.error));
        Report(options, lines);
        return 1;
    }
    lines.push_back(std::string("TILE_FILTER apply result=") + ResultName(report.batch.result) +
                    " revision=" + std::to_string(report.generation) +
                    " changes=" + std::to_string(report.batch.changes.size()) +
                    " noop=" + (report.batch.noop ? "yes" : "no") + " snapshot=" + report.batch.snapshot +
                    " ownership=" + store.OwnershipState() +
                    (options.unlisted_users.empty()
                         ? std::string{}
                         : " unlisted=" + std::to_string(report.unlisted_hidden)) +
                    ProtectedField(options, report.batch));
    for (const VA::ConflictRow& row : report.batch.conflicts)
        lines.push_back("TILE_FILTER apply conflict=" + row.suffix + "|" + row.title_id + "|" +
                        VA::ConflictName(row.conflict));
    for (const VA::SkippedRow& row : report.batch.skipped)
        lines.push_back("TILE_FILTER apply skipped=" + row.title_id + " reason=" + row.reason);
    Report(options, lines);
    return report.batch.result == VA::Result::ok ? 0 : 1;
}

} // namespace

int RunApplyOnce(const ApplyOptions& options, const VisibilityPlan::Mapping& mapping,
                 const std::vector<std::string>& users) {
    return ApplyExport(options, nullptr, mapping, users, nullptr);
}

int RunApplyOnceCsv(const ApplyOptions& options, const std::string& csv,
                    const VisibilityPlan::Mapping& mapping, const std::vector<std::string>& users,
                    VA::Gate* gate) {
    return ApplyExport(options, &csv, mapping, users, gate);
}

int RunStatus(const ApplyOptions& options) {
    std::vector<std::string> lines;
    lines.push_back(std::string("TILE_FILTER status sentinel=") +
                    (FileExists(Join(options.output_dir, kApplySentinelFile)) ? "present" : "absent"));
    std::string text;
    if (!ReadText(Join(options.output_dir, kApplyRecordFile), text)) {
        lines.push_back("TILE_FILTER status last_record=none");
        Report(options, lines);
        return 0;
    }
    VA::BatchJournal journal;
    if (!VA::ParseBatch(text, journal, options.protected_follow)) {
        lines.push_back("TILE_FILTER status last_record=unreadable");
        Report(options, lines);
        return 1;
    }
    lines.push_back("TILE_FILTER status last_record=" + journal.operation +
                    " snapshot=" + journal.snapshot);
    std::map<std::string, int> rows_set;
    for (const VA::Change& change : journal.changes) {
        ++rows_set[change.suffix];
        lines.push_back("TILE_FILTER status change user=" + change.suffix +
                        " title_id=" + change.title_id + " from=" + std::to_string(change.from) +
                        " to=" + std::to_string(change.to));
    }
    for (const auto& [user, count] : rows_set)
        lines.push_back("TILE_FILTER status user=" + user + " rows_set=" + std::to_string(count));
    Report(options, lines);
    return 0;
}

int RunDisable(const ApplyOptions& options) {
    const bool ok = WriteDurable(Join(options.output_dir, kApplySentinelFile), "disabled\n");
    Report(options, {ok ? "TILE_FILTER disable sentinel=created" : "TILE_FILTER disable result=failed"});
    return ok ? 0 : 1;
}

int RunApplyRestore(const ApplyOptions& options, const std::string& operation) {
    std::vector<std::string> lines;
    std::string text;
    VA::BatchJournal journal;
    if (!ReadText(Join(options.output_dir, kApplyRecordFile), text) || !VA::ParseBatch(text, journal, options.protected_follow)) {
        lines.push_back("TILE_FILTER restore result=no_record");
        Report(options, lines);
        return 1;
    }
    if (journal.operation != operation) {
        lines.push_back("TILE_FILTER restore result=operation_mismatch operation=" + operation +
                        " recorded=" + journal.operation);
        Report(options, lines);
        return 1;
    }
    lines.push_back("TILE_FILTER restore operation=" + journal.operation +
                    " database=" + journal.database);
    ApplyStore store(journal.database, options.output_dir, options.cache_path, options.ownership,
                     options.protected_follow);
    if (!store.Open()) {
        lines.push_back("TILE_FILTER restore result=open_failed");
        Report(options, lines);
        return 1;
    }
    const VA::BatchReport report = VA::RestoreOperation(store, journal);
    lines.push_back(std::string("TILE_FILTER restore result=") + ResultName(report.result) +
                    " changes=" + std::to_string(report.changes.size()) +
                    " noop=" + (report.noop ? "yes" : "no") + " ownership=" + store.OwnershipState());
    for (const VA::ConflictRow& row : report.conflicts)
        lines.push_back("TILE_FILTER restore conflict=" + row.suffix + "|" + row.title_id + "|" +
                        VA::ConflictName(row.conflict));
    Report(options, lines);
    return report.result == VA::Result::ok ? 0 : 1;
}

int RunRestoreAll(const ApplyOptions& options) {
    std::vector<std::string> lines;
    std::string index;
    if (!ReadText(Join(options.output_dir, kApplyIndexFile), index)) {
        lines.push_back("TILE_FILTER restore-all result=no_record");
        Report(options, lines);
        return 1;
    }
    std::vector<std::string> operations;
    std::istringstream stream(index);
    for (std::string operation; std::getline(stream, operation);)
        operations.push_back(operation);
    for (auto operation = operations.rbegin(); operation != operations.rend(); ++operation) {
        std::string text;
        VA::BatchJournal journal;
        if (!ReadText(options.output_dir + "/" + kApplyRecordPrefix + *operation + ".txt", text) ||
            !VA::ParseBatch(text, journal, options.protected_follow)) {
            lines.push_back("TILE_FILTER restore-all operation=" + *operation + " result=no_record");
            Report(options, lines);
            return 1;
        }
        ApplyStore store(journal.database, options.output_dir, options.cache_path, options.ownership,
                     options.protected_follow);
        if (!store.Open()) {
            lines.push_back("TILE_FILTER restore-all operation=" + *operation + " result=open_failed");
            Report(options, lines);
            return 1;
        }
        const VA::BatchReport report = VA::RestoreOperation(store, journal);
        lines.push_back("TILE_FILTER restore-all operation=" + *operation + " result=" +
                        ResultName(report.result) + " changes=" + std::to_string(report.changes.size()) +
                        " ownership=" + store.OwnershipState());
        for (const VA::ConflictRow& row : report.conflicts)
            lines.push_back("TILE_FILTER restore-all conflict=" + row.suffix + "|" + row.title_id + "|" +
                            VA::ConflictName(row.conflict));
        if (report.result != VA::Result::ok) {
            Report(options, lines);
            return 1;
        }
    }
    Report(options, lines);
    return 0;
}

} // namespace Eden::TileFilter
