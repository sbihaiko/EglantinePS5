// SPDX-License-Identifier: GPL-3.0-or-later
// The lua catalog adapter (#163): runs a catalog's entry script in an embedded, sandboxed Lua 5.4
// runtime. Each operation call gets its own Lua state, with a 32 MB memory limit, an instruction
// limit and the operation's time limit. The script sees the HTTP, JSON, log and stop host calls.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

struct lua_State;

namespace Eden::Remote {

// Registers the lua adapter under "lua" (EDEN_CATALOG_LUA_ADAPTER reads it at start).
void RegisterLuaCatalogAdapter();

// Limits of one operation call. A host check can shorten them (SetLuaCatalogLimits).
struct LuaCatalogLimits {
    std::chrono::milliseconds list{60000};
    std::chrono::milliseconds cover{15000};
    std::chrono::milliseconds fetch{30000}; // without bytes
    std::uint64_t instructions{1000000000};
};

// Replaces the limits of every call that starts after this; CurrentLuaCatalogLimits reads them.
void SetLuaCatalogLimits(const LuaCatalogLimits& limits);
LuaCatalogLimits CurrentLuaCatalogLimits();

// A host call that another issue adds (#168): the bridge belongs to one operation call. deliver
// sends bytes to the download handle at out_index (true *from_start: byte 0); restart is
// out:restart(); tick asks for the call's stop request, time limit and instruction limit (false
// with *error). Use the bridge only while the host call runs.
struct LuaHostBridge {
    void* context;
    bool (*deliver)(void* context, int out_index, bool from_start, const void* data, std::size_t size,
                    std::string* error);
    bool (*restart)(void* context, int out_index, std::string* error);
    bool (*tick)(void* context, std::string* error);
};

// Called for each new Lua state before the entry script runs; installs its host calls. nullptr
// removes it.
using LuaHostInstall = void (*)(lua_State* state, const LuaHostBridge* bridge);
void SetLuaHostInstall(LuaHostInstall install);

} // namespace Eden::Remote
