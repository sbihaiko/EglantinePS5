// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_AUTOSTART_GAME: the game a session opens with, read once when the app starts. A readable
// path starts that game instead of the home screen, by the same boot path a Continue game takes
// (frontend.cpp returns the path to main.cpp, which starts it). An unreadable value leaves the
// home screen and reports one line that names the path. Unset, nothing changes.
//
// The switch is a value, not a 0/1 flag: set, non-empty and a readable file turns it on. It is
// also applied from env.txt, which main.cpp sets in the environment before the launcher opens.
#pragma once
#include <filesystem>
#include <string>

namespace Eden::Autostart
{

// The switch's name in the process environment.
inline constexpr const char* kSwitch = "EDEN_AUTOSTART_GAME";

enum class Action
{
    Home, // no game from the environment: the home screen opens
    Boot, // start this game instead of the home screen
};

// One reading of the switch.
struct Decision
{
    Action action = Action::Home;
    // The environment's value when it was set: the game to start (Boot), else the value the error
    // line names. Empty when the switch is unset.
    std::string path;
    // The one error line when the value was set but is not a readable file; empty otherwise.
    std::string error;
};

// True when path is a regular file, the test main.cpp makes before it starts a game.
inline bool Readable(const std::string& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

// The decision for the environment's value, parsed once. A set but empty value is unset, so a
// file line "EDEN_AUTOSTART_GAME=" starts nothing.
// readable: the readability test; Readable unless a check supplies its own.
inline Decision Decide(const char* value, bool (*readable)(const std::string&) = Readable)
{
    if (value == nullptr || value[0] == '\0')
        return {};
    Decision decision;
    decision.path = value;
    if (readable(decision.path))
    {
        decision.action = Action::Boot;
        return decision;
    }
    decision.error = std::string{"EDEN_AUTOSTART error=unreadable path="} + decision.path;
    return decision;
}

// The one line a session logs for the switch, with fixed fields in a fixed order. A home screen
// with the switch unset logs nothing: the line is empty.
inline std::string Line(const Decision& decision)
{
    if (decision.action == Action::Boot)
        return std::string{"EDEN_AUTOSTART action=boot path="} + decision.path;
    return decision.error;
}

} // namespace Eden::Autostart
