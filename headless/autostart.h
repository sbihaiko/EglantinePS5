// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_AUTOSTART_GAME: the game a session opens with, read once when the app starts. A readable
// path starts that game instead of the home screen, by the same boot path a Continue game takes
// (main.cpp passes Read's decision to frontend.cpp, which returns the path to main.cpp). An
// unreadable value leaves the home screen and reports one line that names the path. Unset, nothing
// changes.
//
// The switch is a value, not a 0/1 flag: set, non-empty and a readable file turns it on. It is
// also applied from env.txt, which main.cpp sets in the environment before the launcher opens.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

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

// True when path is a regular file that opens, the test the app makes before it starts a game.
// The open matters: is_regular_file alone counts a file the process may not read as readable.
inline bool Readable(const std::string& path)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return false;
    std::ifstream file(path, std::ios::binary);
    return !file.fail();
}

// The decision for one environment value. Decide is only the parse; Read below is the one place
// that looks the value up, and it must run after env.txt applies: a value set there is only in the
// environment after that. A set but empty value is unset, so a file line "EDEN_AUTOSTART_GAME="
// starts nothing.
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

// A getenv-like lookup of kSwitch.
using Lookup = const char* (*)(const char*);

// std::getenv with Read's lookup type (std::getenv returns char*).
inline const char* Getenv(const char* name)
{
    return std::getenv(name);
}

// Reads the switch once, at the session's start and after env.txt applies (main.cpp). No later
// code reads it again: the decision goes to each open and to the one log line.
// lookup: the environment; Getenv unless a check supplies its own.
inline Decision Read(Lookup lookup = Getenv, bool (*readable)(const std::string&) = Readable)
{
    return Decide(lookup(kSwitch), readable);
}

// The game this open starts, or an empty string for the home screen. Only the first open in a
// session applies the switch; every open uses Read's decision and none reads the environment.
inline std::string Opened(const Decision& decision, bool first)
{
    if (!first || decision.action != Action::Boot) return {};
    return decision.path;
}

// The session's opens in order: the app's first open is the launcher opening, and every later one
// is the launcher returning from a game. Next answers true once, then false, so the caller keeps no
// static of its own.
class FirstOpen
{
public:
    // True for the app's opening only. Call once per open, in order.
    bool Next()
    {
        return std::exchange(opening_, false);
    }

private:
    bool opening_ = true;
};

// Reports the session's one line through report (Eden::Report in the app), and returns how many
// lines it reported: one for a boot or an unreadable value, none for the home screen.
template <typename ReportFn>
inline int ReportLine(const Decision& decision, ReportFn&& report)
{
    const std::string line = Line(decision);
    if (line.empty()) return 0;
    report("autostart", line.c_str());
    return 1;
}

// The session's start: one reading of the switch and its one line, in that order. main.cpp calls
// this after the env.txt files apply, so a value they set is in the environment the lookup reads,
// and it passes the returned decision to every open.
// report: the log, Eden::Report in the app. lookup and readable: as Read's.
template <typename ReportFn>
inline Decision Start(ReportFn&& report, Lookup lookup = Getenv,
                      bool (*readable)(const std::string&) = Readable)
{
    const Decision decision = Read(lookup, readable);
    ReportLine(decision, report);
    return decision;
}

} // namespace Eden::Autostart
