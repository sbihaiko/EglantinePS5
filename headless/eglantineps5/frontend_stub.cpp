// SPDX-License-Identifier: GPL-3.0-or-later
// Builds without the PS5 OpenGL SDK have no launcher: it draws with OpenGL.
#include "frontend.h"

#include "../autostart.h"
#include "../multiplayer.h"
#include "diagnostics.h"

std::string SelectEglantinePS5Game(Eden::Multiplayer::RoomClient&, const std::string&,
                                   const Eden::Autostart::Decision&) {
    Eden::Report("menu", "This build has no launcher (it needs the PS5 OpenGL SDK)");
    return {};
}
