// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_AUTOSTART_GAME (autostart.h): the game a session opens with, decided once when the app
// starts. Unset leaves the home screen; a readable path starts the game; a path the app cannot
// read leaves the home screen with one line that names it.
#include "autostart.h"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

bool NeverReadable(const std::string&)
{
    return false;
}

bool AlwaysReadable(const std::string&)
{
    return true;
}

// The environment the checks drive by hand: CountingLookup counts the reads of the switch.
const char* g_value = nullptr;
int g_lookups = 0;

const char* CountingLookup(const char* name)
{
    assert(std::string(name) == Eden::Autostart::kSwitch);
    ++g_lookups;
    return g_value;
}

// The reporter the app is: it records the one line a session logs.
int g_reports = 0;
std::string g_stage;
std::string g_line;

void CountingReport(const char* stage, const char* line)
{
    ++g_reports;
    g_stage = stage;
    g_line = line;
}

} // namespace

int main()
{
    using namespace Eden::Autostart;
    // Unset: the home screen, and no line of this feature (a normal session logs nothing new).
    {
        const Decision decision = Decide(nullptr);
        assert(decision.action == Action::Home);
        assert(decision.path.empty() && decision.error.empty());
        assert(Line(decision).empty());
    }
    // An empty value is unset: an "EDEN_AUTOSTART_GAME=" line starts nothing.
    {
        const Decision decision = Decide("");
        assert(decision.action == Action::Home);
        assert(decision.path.empty() && decision.error.empty());
        assert(Line(decision).empty());
    }
    // A readable path: the game starts, and the one line names the path the app used.
    {
        const Decision decision = Decide("/data/homebrew/PPSA98515/roms/Sky Shepherds.nsp", AlwaysReadable);
        assert(decision.action == Action::Boot);
        assert(decision.path == "/data/homebrew/PPSA98515/roms/Sky Shepherds.nsp");
        assert(decision.error.empty());
        assert(Line(decision) ==
               "EDEN_AUTOSTART action=boot path=/data/homebrew/PPSA98515/roms/Sky Shepherds.nsp");
    }
    // A path the app cannot read: the home screen stays, and one error line names the path.
    {
        const Decision decision = Decide("/data/roms/Missing.nsp", NeverReadable);
        assert(decision.action == Action::Home);
        assert(decision.path == "/data/roms/Missing.nsp");
        assert(decision.error == "EDEN_AUTOSTART error=unreadable path=/data/roms/Missing.nsp");
        assert(Line(decision) == decision.error);
    }
    // AC4: Read looks the switch up once when the session starts. Two opens then use that one
    // decision, and neither reads the environment again.
    {
        g_value = "/data/homebrew/PPSA98515/roms/Sky Shepherds.nsp";
        g_lookups = 0;
        const Decision decision = Read(CountingLookup, AlwaysReadable);
        assert(g_lookups == 1);
        assert(Opened(decision, true) == g_value); // the first open starts the game
        assert(Opened(decision, false).empty());   // a later open shows the home screen
        assert(g_lookups == 1);                    // still one reading of the switch
    }
    // AC5: a boot logs exactly one line, and it names the path the app used.
    {
        g_value = "/data/homebrew/PPSA98515/roms/Sky Shepherds.nsp";
        g_lookups = 0;
        g_reports = 0;
        const Decision decision = Read(CountingLookup, AlwaysReadable);
        assert(ReportLine(decision, CountingReport) == 1);
        assert(g_reports == 1);
        assert(g_stage == "autostart");
        assert(g_line == "EDEN_AUTOSTART action=boot path=" + std::string(g_value));
    }
    // AC2: an unset switch opens the home screen and logs nothing.
    {
        g_value = nullptr;
        g_lookups = 0;
        g_reports = 0;
        const Decision decision = Read(CountingLookup);
        assert(g_lookups == 1);
        assert(Opened(decision, true).empty());
        assert(ReportLine(decision, CountingReport) == 0);
        assert(g_reports == 0);
    }
    // AC3: an unreadable value opens the home screen and logs one line that names the path.
    {
        g_value = "/data/roms/Missing.nsp";
        g_lookups = 0;
        g_reports = 0;
        const Decision decision = Read(CountingLookup, NeverReadable);
        assert(g_lookups == 1);
        assert(Opened(decision, true).empty());
        assert(ReportLine(decision, CountingReport) == 1);
        assert(g_reports == 1);
        assert(g_line == "EDEN_AUTOSTART error=unreadable path=/data/roms/Missing.nsp");
    }
    // AC3 with the real Readable(): a file with no permission bits is not readable, because the
    // app could not open it, and the one error line names its path.
    {
        const std::string path =
            (std::filesystem::temp_directory_path() /
             ("eden-autostart-check-" + std::to_string(getpid()))).string();
        {
            std::ofstream file(path, std::ios::binary);
            file << "game";
        }
        assert(Readable(path)); // the file exists and opens
        assert(chmod(path.c_str(), 0) == 0);
        assert(!Readable(path)); // no permission bits: the open fails
        const Decision decision = Decide(path.c_str());
        assert(decision.action == Action::Home);
        assert(decision.error == "EDEN_AUTOSTART error=unreadable path=" + path);
        assert(Line(decision) == decision.error);
        (void)chmod(path.c_str(), 0600);
        std::error_code remove_error;
        std::filesystem::remove(path, remove_error);
    }
    std::puts("EDEN_AUTOSTART_GAME: unset, empty, readable and unreadable PASS");
    return 0;
}
