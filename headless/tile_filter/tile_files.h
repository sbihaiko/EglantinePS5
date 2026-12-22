// SPDX-License-Identifier: GPL-3.0-or-later
// File and SQLite helpers shared by the single-tile write and the apply-once adapter (spec #195,
// issues #208 and #239).
#pragma once
#include <sqlite3.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../visibility_write.h"

#include <cstdio>
#include <cstddef>
#include <string>
#include <vector>

namespace Eden::TileFilter {

inline constexpr int kBackupPagesPerStep = 256;
inline constexpr int kBackupMaxBusySteps = 150;
inline constexpr int kBackupBusySleepMs = 100;

inline std::string DirectoryOf(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string::npos)
        return ".";
    return path.substr(0, slash == 0 ? 1 : slash);
}

inline bool FsyncPath(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

inline bool WriteDurable(const std::string& path, const std::string& text) {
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

inline bool ReadText(const std::string& path, std::string& text) {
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

inline bool ExecOk(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

inline bool IntegrityOk(sqlite3* db) {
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

inline bool CopyDatabase(sqlite3* source, sqlite3* destination) {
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

// Copies source to snapshot_path. The copy appears under that name only when it is complete and sound.
inline bool WriteSnapshot(sqlite3* source, const std::string& snapshot_path) {
    const std::string temporary = snapshot_path + ".tmp";
    std::remove(temporary.c_str());
    sqlite3* copy = nullptr;
    if (sqlite3_open_v2(temporary.c_str(), &copy, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                        nullptr) != SQLITE_OK) {
        sqlite3_close(copy);
        return false;
    }
    bool ok = CopyDatabase(source, copy) && ExecOk(copy, "PRAGMA journal_mode=DELETE") &&
              IntegrityOk(copy);
    ok = (sqlite3_close(copy) == SQLITE_OK) && ok;
    ok = ok && FsyncPath(temporary) && std::rename(temporary.c_str(), snapshot_path.c_str()) == 0 &&
         FsyncPath(DirectoryOf(snapshot_path));
    if (!ok) {
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}

// The device and inode of a file, or "unavailable" when it cannot be read.
inline std::string FileIdentity(const std::string& path) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0)
        return "unavailable";
    return std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino);
}

// Issue #256: the titleId of every row of the user's table tbl_iconinfo_<suffix>, read only. A bad
// suffix, a missing table or a read error returns false.
inline bool ListTitleRows(sqlite3* db, const std::string& suffix, std::vector<std::string>& titles) {
    titles.clear();
    VisibilityWrite::Target target;
    // The placeholder title only validates the suffix and names the table.
    if (VisibilityWrite::ValidateTarget(suffix, "PPSA00000", target) != VisibilityWrite::TargetError::none)
        return false;
    const std::string sql =
        std::string("SELECT ") + VisibilityWrite::kKeyColumn + " FROM " + target.table;
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        sqlite3_finalize(statement);
        return false;
    }
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(statement, 0);
        if (text != nullptr)
            titles.emplace_back(reinterpret_cast<const char*>(text));
    }
    sqlite3_finalize(statement);
    return rc == SQLITE_DONE;
}

} // namespace Eden::TileFilter
