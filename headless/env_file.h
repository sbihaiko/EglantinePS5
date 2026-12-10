// SPDX-License-Identifier: GPL-3.0-or-later
// env.txt: the app's development switch file, NAME=VALUE per line, applied with setenv before the
// core starts. Three places are read, and a later file wins:
//   /data/eglantineps5/config/env.txt   (the documented place; TestSwitches::Path())
//   <app folder>/env.txt                (/app0 while mounted, read-only over FTP)
//   /data/eglantineps5/env.txt          (the data root, writable, so it wins)
//
// main reads them in that order. The early constructor (headless/main.cpp, PS5_NATIVE) runs before
// the app folder is known, so it reads only the config file and then the data root; main adds the
// app folder's file between them.
//
// EDEN_ENV_NOTICE (set, and not "0") reports what was read: one line for each file found and read,
// with its full path, and a warning when none was found. The switch is read from the process
// environment, never from env.txt: the report of env.txt cannot depend on a file it reports on. It
// only adds those lines; the same files are read and applied with it off. A file in the data root
// that cannot be read (a directory, say) gets a line that names the config path instead.
#pragma once
#include <algorithm>
#include <cstring>
#include <fstream>
#include <istream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace Eden::EnvFile {

// True when a switch's value asks for the behaviour: set, non-empty and not "0". Every EDEN_*
// switch accepts this spelling, so =1, =true, =yes and =on all turn it on. Unset or empty leaves
// it off, which is the default of each switch.
inline bool Truthy(const char* value) {
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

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

// True when path is a regular file that opened; entries hold its lines (none when it is empty).
// A directory is not a file: an open of one succeeds on some platforms, and it applies nothing.
inline bool Read(const std::string& path, std::vector<Entry>& entries) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return false;
    std::ifstream file(path);
    if (!file) return false;
    Parse(file, entries);
    return true;
}

// What the session found, for EDEN_ENV_NOTICE=1. The paths are the ones the app used, so a log
// names where it looked and not where it was expected to look.
struct Notice {
    bool enabled = false;
    std::vector<std::string> searched; // every path the app tried, in order
    std::vector<std::string> read;     // every path the app found and read, in order
    std::string config_path;           // the documented place, for the data-root warning
    std::string data_root_path;        // the data root's file among the searched paths
    bool data_root_exists = false;     // a file or a folder sits at that path
};

// The EDEN_ENV_FILE lines: one per file read, in the order the app read them, a warning when none
// was found, and a warning for a data-root file that is there but could not be read.
inline std::vector<std::string> NoticeLines(const Notice& notice) {
    std::vector<std::string> lines;
    if (!notice.enabled) return lines;
    for (const std::string& path : notice.read) lines.push_back("EDEN_ENV_FILE " + path);
    if (notice.read.empty()) {
        std::string places;
        for (const std::string& path : notice.searched) {
            if (!places.empty()) places += " or ";
            places += path;
        }
        lines.push_back("EDEN_ENV_FILE warning: no env.txt found in " + places);
    }
    const bool data_root_read =
        std::find(notice.read.begin(), notice.read.end(), notice.data_root_path) != notice.read.end();
    if (notice.data_root_exists && !data_root_read) {
        lines.push_back("EDEN_ENV_FILE warning: " + notice.data_root_path +
                        " is not read; env.txt belongs at " + notice.config_path);
    }
    return lines;
}

} // namespace Eden::EnvFile
