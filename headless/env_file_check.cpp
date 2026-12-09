// SPDX-License-Identifier: GPL-3.0-or-later
// env.txt (env_file.h): what a file's lines apply, and what EDEN_ENV_NOTICE=1 says about the two
// files the app reads.
#include "env_file.h"
#include <cassert>
#include <sstream>
#include <string>
#include <vector>

int main() {
    using namespace Eden::EnvFile;
    // The lines NAME=VALUE; a comment, an empty line, a line without '=' and a line without a
    // name apply nothing. A value may be empty and may hold '='. A carriage return is not a value.
    {
        std::istringstream input{
            "EDEN_A=1\r\n"
            "# comment\n"
            "\n"
            "NO_EQUALS\n"
            "=NO_NAME\n"
            "EDEN_B=\n"
            "EDEN_C=2=3\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        assert(entries.size() == 3);
        assert(entries[0].name == "EDEN_A" && entries[0].value == "1" && entries[0].text == "EDEN_A=1");
        assert(entries[1].name == "EDEN_B" && entries[1].value.empty());
        assert(entries[2].name == "EDEN_C" && entries[2].value == "2=3");
    }
    // One line for each file found and read, with its full path: the config folder first, then
    // the app folder (which is read after it and wins).
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.config_read = true;
        notice.app_read = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 2);
        assert(lines[0] == "EDEN_ENV_FILE /data/eglantineps5/config/env.txt");
        assert(lines[1] == "EDEN_ENV_FILE /data/homebrew/PPSA98515/env.txt");
    }
    // A file that opens but has no line to apply is still found and read.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.config_read = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1 && lines[0] == "EDEN_ENV_FILE /data/eglantineps5/config/env.txt");
    }
    // No file found: a warning names both places looked in.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1);
        assert(lines[0] == "EDEN_ENV_FILE warning: no env.txt found in "
                           "/data/eglantineps5/config/env.txt or /data/homebrew/PPSA98515/env.txt");
    }
    // A file in the data root is not read; the line gives the config path instead.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.data_root_present = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 2);
        assert(lines[0] == "EDEN_ENV_FILE warning: no env.txt found in "
                           "/data/eglantineps5/config/env.txt or /data/homebrew/PPSA98515/env.txt");
        assert(lines[1] == "EDEN_ENV_FILE warning: /data/eglantineps5/env.txt is not read; "
                           "env.txt belongs at /data/eglantineps5/config/env.txt");
    }
    // The switch is off by default: the session says nothing.
    {
        Notice notice;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.data_root_present = true;
        assert(NoticeLines(notice).empty());
    }
    // A file that was read reports as read whether or not the other was.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.app_path = "/data/homebrew/PPSA98515/env.txt";
        notice.app_read = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1 && lines[0] == "EDEN_ENV_FILE /data/homebrew/PPSA98515/env.txt");
    }
    return 0;
}
