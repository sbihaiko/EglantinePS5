// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_AUTOSTART_GAME (autostart.h): the game a session opens with, decided once when the app
// starts. Unset leaves the home screen; a readable path starts the game; a path the app cannot
// read leaves the home screen with one line that names it.
#include "autostart.h"
#include <cassert>
#include <cstdio>
#include <string>

namespace {

bool NeverReadable(const std::string&)
{
    return false;
}

bool AlwaysReadable(const std::string&)
{
    return true;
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
    std::puts("EDEN_AUTOSTART_GAME: unset, empty, readable and unreadable PASS");
    return 0;
}
