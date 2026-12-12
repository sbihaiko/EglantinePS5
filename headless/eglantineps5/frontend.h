#pragma once

#include <string>
#include "../autostart.h"
#include "../multiplayer.h"

// The game the launcher opens: the autostart decision's path on the first open, else the home
// screen's choice. main.cpp reads the switch once and passes the same decision to every open.
std::string SelectEglantinePS5Game(Eden::Multiplayer::RoomClient& rooms, const std::string& launch_error,
                                   const Eden::Autostart::Decision& autostart);
