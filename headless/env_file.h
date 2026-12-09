// SPDX-License-Identifier: GPL-3.0-or-later
// env.txt: the app's development switch file, NAME=VALUE per line, applied with setenv before the
// core starts. The app reads two: /data/eglantineps5/config/env.txt and then <app folder>/env.txt
// (the app folder's file is read after it and wins). A file in the data root,
// /data/eglantineps5/env.txt, is not one of them.
//
// EDEN_ENV_NOTICE=1 reports what was read: one line for each file found and read, with its full
// path, a warning when neither was found, and a line that names a data root file as not read.
// The switch is read from the process environment, never from env.txt: the report of env.txt
// cannot depend on a file it reports on. It is off unless set, so a release build says nothing.
#pragma once
#include <fstream>
#include <istream>
#include <string>
#include <vector>

namespace Eden::EnvFile {

// One applied line: its name and value, and the line as the app prints it after "EDEN_ENV ".
struct Entry {
    std::string name;
    std::string value;
    std::string text;
};

// The NAME=VALUE lines of a stream. An empty line, a line starting with '#', one without '=' and
// one without a name apply nothing. The value may be empty and may hold '='. A line ending is not
// part of the value.
inline void Parse(std::istream& input, std::vector<Entry>& entries) {
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto split = line.find('=');
        if (line.empty() || line[0] == '#' || split == std::string::npos || split == 0) continue;
        entries.push_back(Entry{line.substr(0, split), line.substr(split + 1), line});
    }
}

// True when the file opened; entries hold its lines (none when it is empty).
inline bool Read(const std::string& path, std::vector<Entry>& entries) {
    std::ifstream file(path);
    if (!file) return false;
    Parse(file, entries);
    return true;
}

// What the session found, for EDEN_ENV_NOTICE=1. The paths are the ones the app used, so a log
// names where it looked and not where it was expected to look.
struct Notice {
    bool enabled = false;
    std::string config_path;
    std::string app_path;
    std::string data_root_path;
    bool config_read = false;
    bool app_read = false;
    bool data_root_present = false;
};

// The EDEN_ENV_FILE lines, in order: one per file read (config first, then the app folder), a
// warning when neither was found, and a warning for a data root file, which is not read.
inline std::vector<std::string> NoticeLines(const Notice& notice) {
    std::vector<std::string> lines;
    if (!notice.enabled) return lines;
    if (notice.config_read) lines.push_back("EDEN_ENV_FILE " + notice.config_path);
    if (notice.app_read) lines.push_back("EDEN_ENV_FILE " + notice.app_path);
    if (!notice.config_read && !notice.app_read) {
        lines.push_back("EDEN_ENV_FILE warning: no env.txt found in " + notice.config_path + " or " +
                        notice.app_path);
    }
    if (notice.data_root_present) {
        lines.push_back("EDEN_ENV_FILE warning: " + notice.data_root_path +
                        " is not read; env.txt belongs at " + notice.config_path);
    }
    return lines;
}

} // namespace Eden::EnvFile
