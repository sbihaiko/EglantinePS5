// SPDX-License-Identifier: GPL-3.0-or-later
// env.txt (env_file.h): what a file's lines apply, and what EDEN_ENV_NOTICE=1 says about the
// files the app reads.
#include "env_file.h"
#include "game_env_file.h"
#include <cassert>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace {
std::string Value(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : "<unset>";
}
} // namespace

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
    // A switch's value is truthy when it is set, non-empty and not "0": every EDEN_* switch reads
    // the same spellings, so the issue's NAME=VALUE with =true turns the behaviour on as =1 does.
    {
        std::istringstream input{"EDEN_FRAMEGEN_REQUIRE_LOSSLESS=true\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        assert(entries.size() == 1 && entries[0].value == "true");
        assert(Truthy(entries[0].value.c_str()));
        assert(Truthy("1") && Truthy("yes") && Truthy("on"));
        assert(!Truthy(nullptr) && !Truthy("") && !Truthy("0"));
    }
    // Read opens files only: the current folder is not a file, and neither is a missing path.
    {
        std::vector<Entry> entries;
        assert(!Read(".", entries));
        assert(!Read("/nonexistent/eglantineps5/env.txt", entries));
    }
    // One line for each file read, in the order the app read them: the config folder, the app
    // folder, and the data root, which is read last and wins.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, "/data/homebrew/PPSA98515/env.txt",
                           notice.data_root_path};
        notice.read = notice.searched;
        notice.data_root_exists = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 3);
        assert(lines[0] == "EDEN_ENV_FILE /data/eglantineps5/config/env.txt");
        assert(lines[1] == "EDEN_ENV_FILE /data/homebrew/PPSA98515/env.txt");
        assert(lines[2] == "EDEN_ENV_FILE /data/eglantineps5/env.txt");
    }
    // A data-root file that was read is reported as read, not as a warning: main applies it.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, notice.data_root_path};
        notice.read = {notice.data_root_path};
        notice.data_root_exists = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1 && lines[0] == "EDEN_ENV_FILE /data/eglantineps5/env.txt");
    }
    // No file found: a warning names every place looked in, in order.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, "/data/homebrew/PPSA98515/env.txt",
                           notice.data_root_path};
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1);
        assert(lines[0] == "EDEN_ENV_FILE warning: no env.txt found in "
                           "/data/eglantineps5/config/env.txt or /data/homebrew/PPSA98515/env.txt "
                           "or /data/eglantineps5/env.txt");
    }
    // A data-root path that is there but could not be read (a folder, say) gets a line that
    // gives the config path instead.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, "/data/homebrew/PPSA98515/env.txt",
                           notice.data_root_path};
        notice.data_root_exists = true;
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 2);
        assert(lines[1] == "EDEN_ENV_FILE warning: /data/eglantineps5/env.txt is not read; "
                           "env.txt belongs at /data/eglantineps5/config/env.txt");
    }
    // The config path and the app path can name one file. main reads it once, so the report has
    // one entry and one line.
    {
        Notice notice;
        notice.enabled = true;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, notice.config_path, notice.data_root_path};
        notice.read = {notice.config_path};
        const auto lines = NoticeLines(notice);
        assert(lines.size() == 1 && lines[0] == "EDEN_ENV_FILE /data/eglantineps5/config/env.txt");
    }
    // The switch is off by default: the session says nothing.
    {
        Notice notice;
        notice.config_path = "/data/eglantineps5/config/env.txt";
        notice.data_root_path = "/data/eglantineps5/env.txt";
        notice.searched = {notice.config_path, notice.data_root_path};
        notice.data_root_exists = true;
        assert(NoticeLines(notice).empty());
    }
    // A game's switch file uses the env.txt lines: NAME=VALUE, with # comments.
    {
        std::istringstream input{"# To the Moon\nEDEN_NX2_TC_GPU_DROP_WRITEBACK=0\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        assert(entries.size() == 1 && entries[0].name == "EDEN_NX2_TC_GPU_DROP_WRITEBACK" &&
               entries[0].value == "0");
    }
    // The file is named by the title ID in upper-case hex, as settings_store.h names a game.
    assert(Eden::GameEnv::TitleKey(0x0400486024DEC000ULL) == "0400486024DEC000");
    // A switch the app reads once per process cannot change for one game.
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_NX2_MEM_TRACE"));
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_ENV_NOTICE"));
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_LOADING_TEXTURE"));
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_PS5_MIC"));
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_PS5_SYSMIX_READY"));
    assert(Eden::GameEnv::ReadOnceAtStart("EDEN_STARTUP_FRAME_TRACE"));
    assert(!Eden::GameEnv::ReadOnceAtStart("EDEN_NX2_TC_KEEP_GPU_DEPTH"));
    assert(!Eden::GameEnv::ReadOnceAtStart("EDEN_NX2_TC_GPU_DROP_WRITEBACK"));
    // A game's entries replace the env.txt values for its launch. When the launch ends, a switch
    // env.txt set has its value back, and a switch env.txt did not set is unset again.
    {
        setenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK", "1", 1);
        unsetenv("EDEN_TEST_GAME_NEW");
        unsetenv("EDEN_NX2_MEM_TRACE");
        std::istringstream input{"EDEN_NX2_TC_GPU_DROP_WRITEBACK=0\nEDEN_TEST_GAME_NEW=1\n"
                                 "EDEN_NX2_MEM_TRACE=1\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        std::vector<std::string> log;
        {
            Eden::GameEnv::Overrides overrides;
            overrides.Apply("0400486024DEC000", entries, log);
            assert(Value("EDEN_NX2_TC_GPU_DROP_WRITEBACK") == "0");
            assert(Value("EDEN_TEST_GAME_NEW") == "1");
            assert(Value("EDEN_NX2_MEM_TRACE") == "<unset>");
        }
        assert(log.size() == 3);
        assert(log[0] == "EDEN_ENV_GAME 0400486024DEC000 EDEN_NX2_TC_GPU_DROP_WRITEBACK=0");
        assert(log[1] == "EDEN_ENV_GAME 0400486024DEC000 EDEN_TEST_GAME_NEW=1");
        assert(log[2] == "EDEN_ENV_GAME 0400486024DEC000 EDEN_NX2_MEM_TRACE ignored: read at app start");
        assert(Value("EDEN_NX2_TC_GPU_DROP_WRITEBACK") == "1");
        assert(Value("EDEN_TEST_GAME_NEW") == "<unset>");
        assert(Value("EDEN_NX2_MEM_TRACE") == "<unset>");
    }
    // Two entries for one name apply in file order and restore in reverse, so env.txt's value returns.
    {
        setenv("EDEN_TEST_GAME_TWICE", "env", 1);
        std::istringstream input{"EDEN_TEST_GAME_TWICE=1\nEDEN_TEST_GAME_TWICE=2\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        std::vector<std::string> log;
        {
            Eden::GameEnv::Overrides overrides;
            overrides.Apply("0400486024DEC000", entries, log);
            assert(Value("EDEN_TEST_GAME_TWICE") == "2");
        }
        assert(Value("EDEN_TEST_GAME_TWICE") == "env");
    }
    // An ignored switch is logged once, however many of its lines the file holds.
    {
        std::istringstream input{"EDEN_NX2_MEM_TRACE=1\nEDEN_NX2_MEM_TRACE=1\n"};
        std::vector<Entry> entries;
        Parse(input, entries);
        std::vector<std::string> log;
        Eden::GameEnv::Overrides overrides;
        overrides.Apply("0400486024DEC000", entries, log);
        assert(log.size() == 1 && Value("EDEN_NX2_MEM_TRACE") == "<unset>");
    }
    return 0;
}
