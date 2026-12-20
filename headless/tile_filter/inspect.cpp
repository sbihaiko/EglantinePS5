// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only app.db snapshot for the tile filter inspect mode (spec #195, issue #203).
#include "inspect.h"
#include "switch.h"
#include "../visibility_scan.h"
#include <sqlite3.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace Eden::TileFilter {
namespace {

constexpr int kBackupPagesPerStep = 256;
constexpr int kBackupTimeoutMs = 15000;

struct Database {
    sqlite3* handle = nullptr;
    ~Database()
    {
        if (handle != nullptr)
            sqlite3_close(handle);
    }
};

bool EnsureDirectories(const std::string& path, std::string& error)
{
    if (path.empty()) {
        error = "output directory is empty";
        return false;
    }
    std::string current;
    std::size_t index = 0;
    if (path[0] == '/') {
        current = "/";
        index = 1;
    }
    while (index <= path.size()) {
        const std::size_t slash = path.find('/', index);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        const std::string part = path.substr(index, end - index);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/')
                current += '/';
            current += part;
            if (mkdir(current.c_str(), 0777) != 0 && errno != EEXIST) {
                error = "cannot create directory " + current + ": " + std::strerror(errno);
                return false;
            }
        }
        if (slash == std::string::npos)
            break;
        index = slash + 1;
    }
    struct stat info {};
    if (stat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
        error = "output path is not a directory: " + path;
        return false;
    }
    return true;
}

bool WriteLog(const std::string& path, const std::vector<std::string>& lines)
{
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr)
        return false;
    for (const std::string& line : lines)
        std::fprintf(file, "%s\n", line.c_str());
    const bool ok = std::ferror(file) == 0;
    if (std::fclose(file) != 0)
        return false;
    return ok;
}

bool NormalizeSnapshotJournal(sqlite3* db, std::string& error)
{
    sqlite3_stmt* statement = nullptr;
    int rc = sqlite3_prepare_v2(db, "PRAGMA journal_mode=DELETE", -1, &statement, nullptr);
    if (rc != SQLITE_OK) {
        error = std::string("cannot prepare journal_mode on snapshot: ") + sqlite3_errmsg(db);
        return false;
    }
    std::string mode;
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(statement, 0);
        if (text != nullptr)
            mode = reinterpret_cast<const char*>(text);
    }
    const int final_rc = rc;
    sqlite3_finalize(statement);
    if (final_rc != SQLITE_DONE || mode != "delete") {
        error = "cannot set snapshot journal_mode=DELETE: " + mode + " (" +
                sqlite3_errstr(final_rc) + ")";
        return false;
    }
    return true;
}

bool CheckSnapshotIntegrity(sqlite3* db, std::string& error)
{
    sqlite3_stmt* statement = nullptr;
    int rc = sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &statement, nullptr);
    if (rc != SQLITE_OK) {
        error = std::string("cannot prepare integrity_check on snapshot: ") + sqlite3_errmsg(db);
        return false;
    }
    std::string result;
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(statement, 0);
        if (!result.empty())
            result += "; ";
        if (text != nullptr)
            result += reinterpret_cast<const char*>(text);
    }
    const int final_rc = rc;
    sqlite3_finalize(statement);
    if (final_rc != SQLITE_DONE) {
        error = std::string("integrity_check failed: ") + sqlite3_errstr(final_rc);
        return false;
    }
    if (result != "ok") {
        error = "snapshot integrity_check: " + result;
        return false;
    }
    return true;
}

long long ElapsedMs(const std::chrono::steady_clock::time_point& start,
                    const std::chrono::steady_clock::time_point& now)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
}

std::string Elapsed(const std::chrono::steady_clock::time_point& start,
                    const std::chrono::steady_clock::time_point& now)
{
    return std::to_string(ElapsedMs(start, now)) + "ms";
}

bool ReadText(const std::string& path, std::string& text)
{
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

// Reads each forwarder folder's forwarder.json and param.json. The folder name only locates the
// files; the tile identity comes from the metadata.
std::vector<VisibilityPlan::TileRecord> ScanForwarders(const std::string& root)
{
    std::vector<VisibilityPlan::TileRecord> tiles;
    DIR* dir = opendir(root.c_str());
    if (dir == nullptr)
        return tiles;
    while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        std::string forwarder;
        std::string param;
        if (!ReadText(root + "/" + name + "/forwarder.json", forwarder))
            continue;
        ReadText(root + "/" + name + "/sce_sys/param.json", param);
        tiles.push_back(VisibilityScan::ParseForwarder(forwarder, param));
    }
    closedir(dir);
    std::sort(tiles.begin(), tiles.end(), [](const VisibilityPlan::TileRecord& a,
                                             const VisibilityPlan::TileRecord& b) {
        return a.title_id != b.title_id ? a.title_id < b.title_id : a.rom < b.rom;
    });
    return tiles;
}

// Reads the catalog and the cached matrix export, then appends the plan lines. It reads files only.
void AppendVisibilityPlan(const InspectOptions& options, std::vector<std::string>& lines)
{
    std::string catalog_text;
    VisibilityScan::Catalog catalog;
    if (!ReadText(options.visibility_catalog, catalog_text) ||
        !VisibilityScan::ParseCatalog(catalog_text, catalog)) {
        lines.push_back("TILE_FILTER plan catalog=unreadable result=error");
        return;
    }
    std::string cache_text;
    if (!ReadText(options.visibility_cache, cache_text)) {
        lines.push_back("TILE_FILTER plan cache=missing result=error");
        return;
    }
    const VisibilityMatrix::Result parsed = VisibilityMatrix::Parse(cache_text);
    if (!parsed.ok) {
        lines.push_back(std::string("TILE_FILTER plan cache=rejected result=error error=") +
                        VisibilityMatrix::ErrorName(parsed.error));
        return;
    }
    lines.push_back("TILE_FILTER plan cache=ok revision=" + std::to_string(parsed.matrix.revision) +
                    " users=" + std::to_string(parsed.matrix.users.size()) +
                    " games=" + std::to_string(parsed.matrix.games.size()));

    std::vector<VisibilityPlan::CatalogGame> games;
    for (const VisibilityMatrix::Game& row : parsed.matrix.games) {
        VisibilityPlan::CatalogGame game{row.game_key, row.system_or_core, {}};
        for (const VisibilityPlan::CatalogGame& known : catalog.games)
            if (known.game_key == row.game_key && known.system_or_core == row.system_or_core)
                game.rom = known.rom;
        games.push_back(std::move(game));
    }
    const std::vector<VisibilityPlan::NativeGame> natives =
        options.visibility_native ? catalog.natives : std::vector<VisibilityPlan::NativeGame>{};
    const VisibilityPlan::Mapping mapping =
        VisibilityPlan::Resolve(ScanForwarders(kForwarderRoot), games, catalog.roots, natives);
    for (const std::string& line : VisibilityScan::Report(mapping, parsed.matrix, catalog.users))
        lines.push_back(line);
}

} // namespace

InspectResult Inspect(const InspectOptions& options)
{
    InspectResult result;
    result.snapshot_path = options.output_dir + "/" + kSnapshotFile;
    result.log_path = options.output_dir + "/" + kLogFile;
    std::vector<std::string> lines;
    std::string error;

    if (!EnsureDirectories(options.output_dir, error)) {
        result.error = error;
        return result;
    }
    lines.push_back("TILE_FILTER mode=inspect");
    lines.push_back("TILE_FILTER database=" + options.database_path);
    lines.push_back("TILE_FILTER snapshot=" + result.snapshot_path);

    const std::string temporary_path =
        result.snapshot_path + ".tmp." + std::to_string(static_cast<long>(getpid()));
    if (std::remove(temporary_path.c_str()) != 0 && errno != ENOENT) {
        result.error = "cannot remove stale temporary snapshot " + temporary_path + ": " +
                       std::strerror(errno);
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }

    Database source;
    int rc = sqlite3_open_v2(options.database_path.c_str(), &source.handle,
                             SQLITE_OPEN_READONLY, nullptr);
    if (rc != SQLITE_OK) {
        result.error = "cannot open live database read-only: " +
                       std::string(source.handle != nullptr ? sqlite3_errmsg(source.handle)
                                                            : sqlite3_errstr(rc));
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    // sqlite3_open_v2 with SQLITE_OPEN_READONLY must give a read-only connection. Refuse to
    // continue if it did not, so inspect can never write the live database.
    const int read_only = sqlite3_db_readonly(source.handle, "main");
    result.live_database_read_only = read_only == 1;
    if (read_only != 1) {
        result.error = "live database connection is not read-only";
        lines.push_back("TILE_FILTER live_read_only=no");
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    lines.push_back("TILE_FILTER live_read_only=yes");
    sqlite3_busy_timeout(source.handle, 5000);

    Database destination;
    rc = sqlite3_open_v2(temporary_path.c_str(), &destination.handle,
                         SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        result.error = "cannot create snapshot file: " +
                       std::string(destination.handle != nullptr
                                       ? sqlite3_errmsg(destination.handle)
                                       : sqlite3_errstr(rc));
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }

    sqlite3_backup* backup =
        sqlite3_backup_init(destination.handle, "main", source.handle, "main");
    if (backup == nullptr) {
        result.error = std::string("sqlite3_backup_init failed: ") +
                       sqlite3_errmsg(destination.handle);
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }

    const auto started = std::chrono::steady_clock::now();
    int step_rc = SQLITE_OK;
    bool completed = false;
    int retries = 0;
    for (;;) {
        step_rc = sqlite3_backup_step(backup, kBackupPagesPerStep);
        if (step_rc == SQLITE_DONE) {
            completed = true;
            break;
        }
        if (step_rc == SQLITE_OK) {
            if (ElapsedMs(started, std::chrono::steady_clock::now()) >= kBackupTimeoutMs)
                break;
            continue;
        }
        if (step_rc == SQLITE_BUSY || step_rc == SQLITE_LOCKED) {
            ++retries;
            if (ElapsedMs(started, std::chrono::steady_clock::now()) >= kBackupTimeoutMs)
                break;
            sqlite3_sleep(100);
            continue;
        }
        break;
    }
    const int remaining = sqlite3_backup_remaining(backup);
    const int pagecount = sqlite3_backup_pagecount(backup);
    const int finish_rc = sqlite3_backup_finish(backup);
    result.backup_pages = pagecount;
    result.backup_retries = retries;
    result.backup_completed =
        completed && finish_rc == SQLITE_OK && remaining == 0 && step_rc == SQLITE_DONE;
    lines.push_back("TILE_FILTER backup_pages=" + std::to_string(pagecount));
    lines.push_back("TILE_FILTER backup_remaining=" + std::to_string(remaining));
    lines.push_back("TILE_FILTER backup_retries=" + std::to_string(retries));
    lines.push_back(std::string("TILE_FILTER backup_complete=") +
                    (result.backup_completed ? "yes" : "no"));
    if (!result.backup_completed) {
        result.error = "sqlite3_backup did not complete: step=" + std::to_string(step_rc) + " (" +
                       sqlite3_errstr(step_rc) + "), finish=" + std::to_string(finish_rc) + " (" +
                       sqlite3_errstr(finish_rc) + "), remaining=" + std::to_string(remaining) +
                       ", retries=" + std::to_string(retries) + ", elapsed=" +
                       Elapsed(started, std::chrono::steady_clock::now());
        sqlite3_close(destination.handle);
        destination.handle = nullptr;
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }

    if (!NormalizeSnapshotJournal(destination.handle, error) ||
        !CheckSnapshotIntegrity(destination.handle, error)) {
        result.error = error;
        sqlite3_close(destination.handle);
        destination.handle = nullptr;
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    result.integrity_ok = true;
    lines.push_back("TILE_FILTER integrity_check=ok");
    if (options.visibility_plan)
        AppendVisibilityPlan(options, lines);
    if (sqlite3_close(destination.handle) != SQLITE_OK) {
        destination.handle = nullptr;
        result.error = "cannot close snapshot database cleanly";
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    destination.handle = nullptr;

    // Flush the completed snapshot before it takes its final name. A failed fsync does not discard
    // a complete snapshot; the backup completion and integrity check are the pass condition.
    const int fd = open(temporary_path.c_str(), O_RDONLY);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
    if (std::rename(temporary_path.c_str(), result.snapshot_path.c_str()) != 0) {
        result.error = "cannot rename snapshot into place: " + std::string(std::strerror(errno));
        std::remove(temporary_path.c_str());
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    if (sqlite3_close(source.handle) != SQLITE_OK) {
        source.handle = nullptr;
        result.error = "cannot close live database connection cleanly";
        lines.push_back("TILE_FILTER result=error " + result.error);
        WriteLog(result.log_path, lines);
        return result;
    }
    source.handle = nullptr;

    result.ok = true;
    lines.push_back("TILE_FILTER result=ok");
    for (const std::string& line : lines)
        std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (!WriteLog(result.log_path, lines)) {
        result.ok = false;
        result.error = "cannot write log " + result.log_path;
        return result;
    }
    return result;
}

} // namespace Eden::TileFilter
