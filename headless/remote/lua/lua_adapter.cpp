// SPDX-License-Identifier: GPL-3.0-or-later
// The lua catalog adapter; see lua_adapter.h.
#include "remote/lua/lua_adapter.h"

#include "remote/catalog.h"
#include "remote/ftp_read.h"
#include "remote/http.h"
#include "remote/smb_read.h"
#include "remote/source.h"
#include "remote/switches.h"

#include <lua.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eden::Remote {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMemoryLimit = 32u * 1024u * 1024u;
constexpr std::size_t kMaxResponse = kMemoryLimit;
constexpr int kHookCount = 1000;
constexpr const char* kOutMeta = "eglantine.catalog.download";

std::mutex g_limits_lock;
LuaCatalogLimits g_limits{};

std::mutex g_install_lock;
LuaHostInstall g_install = nullptr;

std::string JsonScalarText(const nlohmann::json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (value.is_number_float()) return std::to_string(value.get<double>());
    return {};
}

std::string SettingText(const nlohmann::json& settings, const std::string& key) {
    if (!settings.is_object()) return {};
    const auto found = settings.find(key);
    if (found == settings.end()) return {};
    return JsonScalarText(*found);
}

struct Config {
    CatalogManifest manifest;
    nlohmann::json settings;
    std::string script;
    std::string source_name;
    std::string address_text;
    std::vector<std::string> secrets;

    std::string Mask(const std::string& text) const {
        std::string out = text;
        for (const std::string& secret : secrets) {
            if (secret.empty()) continue;
            std::size_t at = 0;
            while ((at = out.find(secret, at)) != std::string::npos) {
                out.replace(at, secret.size(), "***");
                at += 3;
            }
        }
        return out;
    }
};

struct CallContext;
struct DownloadOut {
    CallContext* ctx = nullptr;
    bool begun = false;
    bool restart_pending = false;
};

struct CallContext {
    enum class Op : std::uint8_t { List, Cover, Fetch };
    Op op = Op::List;
    const Config* config = nullptr;
    std::chrono::milliseconds time_limit{60000};
    Clock::time_point started{};
    Clock::time_point last_progress{};
    std::uint64_t instructions = 0;
    std::uint64_t instruction_limit = 1000000000;
    Stopped stopped;
    Receiver* receiver = nullptr;
    lua_State* state = nullptr;
    std::string failure;
    LuaHostBridge bridge{};
};

struct MemoryState {
    std::size_t used = 0;
    std::size_t limit = kMemoryLimit;
};

struct alignas(std::max_align_t) BlockHeader {
    std::size_t size;
};

void* LuaAlloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
    (void)osize;
    MemoryState* memory = static_cast<MemoryState*>(ud);
    if (ptr == nullptr) {
        if (nsize == 0) return nullptr;
        if (nsize > memory->limit || memory->used > memory->limit - nsize) return nullptr;
        BlockHeader* block = static_cast<BlockHeader*>(std::malloc(sizeof(BlockHeader) + nsize));
        if (block == nullptr) return nullptr;
        block->size = nsize;
        memory->used += nsize;
        return block + 1;
    }
    BlockHeader* block = static_cast<BlockHeader*>(ptr) - 1;
    if (nsize == 0) {
        if (block->size <= memory->used) memory->used -= block->size;
        else memory->used = 0;
        std::free(block);
        return nullptr;
    }
    const std::size_t old = block->size;
    if (nsize > old && (nsize - old > memory->limit - memory->used)) return nullptr;
    if (nsize > memory->limit) return nullptr;
    BlockHeader* next = static_cast<BlockHeader*>(std::realloc(block, sizeof(BlockHeader) + nsize));
    if (next == nullptr) return nullptr;
    if (nsize >= old) memory->used += nsize - old;
    else memory->used -= old - nsize;
    next->size = nsize;
    return next + 1;
}

void Hook(lua_State* L, lua_Debug* ar);

void ArmHook(CallContext& ctx) {
    if (ctx.state != nullptr) lua_sethook(ctx.state, Hook, LUA_MASKCOUNT, 1);
}

const char* UpdateFailure(CallContext& ctx) {
    if (!ctx.failure.empty()) return ctx.failure.c_str();
    bool stop = false;
    if (ctx.op == CallContext::Op::Fetch) {
        if (ctx.receiver != nullptr) stop = ctx.receiver->stopped();
    } else if (ctx.stopped) {
        stop = ctx.stopped();
    }
    if (stop) {
        ctx.failure = "Stopped";
        ArmHook(ctx);
        return ctx.failure.c_str();
    }
    if (ctx.instructions > ctx.instruction_limit) {
        ctx.failure = "instruction limit";
        ArmHook(ctx);
        return ctx.failure.c_str();
    }
    const Clock::time_point now = Clock::now();
    const bool expired = ctx.op == CallContext::Op::Fetch ? (now - ctx.last_progress >= ctx.time_limit)
                                                          : (now - ctx.started >= ctx.time_limit);
    if (expired) {
        ctx.failure = "time limit";
        ArmHook(ctx);
        return ctx.failure.c_str();
    }
    return nullptr;
}

void Hook(lua_State* L, lua_Debug* ar) {
    (void)ar;
    CallContext* ctx = *static_cast<CallContext**>(lua_getextraspace(L));
    if (ctx == nullptr) return;
    ctx->instructions += kHookCount;
    const char* reason = UpdateFailure(*ctx);
    if (reason != nullptr) {
        lua_pushstring(L, reason);
        lua_error(L);
    }
}

bool TickCall(CallContext& ctx, std::string* error) {
    const char* reason = UpdateFailure(ctx);
    if (reason != nullptr) {
        if (error != nullptr) *error = reason;
        return false;
    }
    return true;
}

bool DeliverToOut(DownloadOut& out, bool from_start, const void* data, std::size_t size, std::string* error) {
    CallContext& ctx = *out.ctx;
    std::string reason;
    if (!TickCall(ctx, &reason)) {
        if (error != nullptr) *error = reason;
        return false;
    }
    if (!out.begun) {
        const bool restart = out.restart_pending || from_start;
        if (!ctx.receiver->begin(restart)) {
            const std::string message = ctx.receiver->stopped() ? "Stopped" : "the download stopped";
            if (ctx.receiver->stopped()) {
                ctx.failure = "Stopped";
                ArmHook(ctx);
            }
            if (error != nullptr) *error = message;
            return false;
        }
        out.begun = true;
        out.restart_pending = false;
    } else if (out.restart_pending) {
        if (!ctx.receiver->begin(true)) {
            const std::string message = ctx.receiver->stopped() ? "Stopped" : "the download stopped";
            if (ctx.receiver->stopped()) {
                ctx.failure = "Stopped";
                ArmHook(ctx);
            }
            if (error != nullptr) *error = message;
            return false;
        }
        out.restart_pending = false;
    }
    if (size > 0 && !ctx.receiver->take(data, size)) {
        const bool stopped = ctx.receiver->stopped();
        if (stopped) {
            ctx.failure = "Stopped";
            ArmHook(ctx);
        }
        if (error != nullptr) *error = stopped ? "Stopped" : "the download stopped";
        return false;
    }
    ctx.last_progress = Clock::now();
    return true;
}

CallContext* ContextOf(lua_State* L) {
    return *static_cast<CallContext**>(lua_getextraspace(L));
}

int FailText(lua_State* L, const CallContext* ctx, const std::string& message) {
    const std::string masked = ctx != nullptr && ctx->config != nullptr ? ctx->config->Mask(message) : message;
    lua_pushnil(L);
    lua_pushlstring(L, masked.data(), masked.size());
    return 2;
}

void RawField(lua_State* L, int table, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, table);
}

bool ReadStringValue(lua_State* L, int index, std::string* out) {
    if (lua_type(L, index) != LUA_TSTRING) return false;
    std::size_t size = 0;
    const char* text = lua_tolstring(L, index, &size);
    if (text == nullptr) return false;
    out->assign(text, size);
    return true;
}

std::string FieldString(lua_State* L, int table, const char* key) {
    RawField(L, table, key);
    std::string out;
    (void)ReadStringValue(L, lua_gettop(L), &out);
    lua_pop(L, 1);
    return out;
}

bool FieldBool(lua_State* L, int table, const char* key) {
    RawField(L, table, key);
    const bool value = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return value;
}

std::uint64_t FieldUInt(lua_State* L, int table, const char* key) {
    RawField(L, table, key);
    std::uint64_t value = 0;
    if (lua_type(L, -1) == LUA_TNUMBER) {
        if (lua_isinteger(L, -1)) {
            const lua_Integer number = lua_tointeger(L, -1);
            if (number > 0) value = static_cast<std::uint64_t>(number);
        } else {
            const lua_Number number = lua_tonumber(L, -1);
            if (number > 0 && std::isfinite(static_cast<double>(number)))
                value = static_cast<std::uint64_t>(number);
        }
    }
    lua_pop(L, 1);
    return value;
}

void PushSettings(lua_State* L, const nlohmann::json& settings) {
    lua_newtable(L);
    if (!settings.is_object()) return;
    const int table = lua_gettop(L);
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        const nlohmann::json& value = it.value();
        if (value.is_string()) {
            const std::string& text = value.get_ref<const std::string&>();
            lua_pushlstring(L, text.data(), text.size());
        } else if (value.is_boolean()) {
            lua_pushboolean(L, value.get<bool>() ? 1 : 0);
        } else if (value.is_number_unsigned()) {
            lua_pushinteger(L, static_cast<lua_Integer>(value.get<std::uint64_t>()));
        } else if (value.is_number_integer()) {
            lua_pushinteger(L, static_cast<lua_Integer>(value.get<std::int64_t>()));
        } else if (value.is_number_float()) {
            lua_pushnumber(L, static_cast<lua_Number>(value.get<double>()));
        } else {
            continue;
        }
        lua_pushlstring(L, it.key().data(), it.key().size());
        lua_insert(L, -2);
        lua_rawset(L, table);
    }
}

void PushFile(lua_State* L, const SourceFile& file) {
    lua_newtable(L);
    const int table = lua_gettop(L);
    lua_pushlstring(L, file.id.data(), file.id.size());
    lua_setfield(L, table, "id");
    lua_pushlstring(L, file.name.data(), file.name.size());
    lua_setfield(L, table, "name");
    lua_pushinteger(L, static_cast<lua_Integer>(file.size));
    lua_setfield(L, table, "size");
    const char* kind = "game";
    if (file.kind == FileKind::update) kind = "update";
    else if (file.kind == FileKind::dlc) kind = "dlc";
    lua_pushstring(L, kind);
    lua_setfield(L, table, "kind");
    if (file.hash_algorithm != HashAlgorithm::none && !file.hash.empty()) {
        lua_newtable(L);
        const int hash_table = lua_gettop(L);
        lua_pushlstring(L, file.hash.data(), file.hash.size());
        lua_setfield(L, hash_table, HashAlgorithmName(file.hash_algorithm));
        lua_setfield(L, table, "hash");
    }
}

void PushGame(lua_State* L, const SourceGame& game) {
    lua_newtable(L);
    const int table = lua_gettop(L);
    lua_pushlstring(L, game.id.data(), game.id.size());
    lua_setfield(L, table, "id");
    lua_pushlstring(L, game.name.data(), game.name.size());
    lua_setfield(L, table, "name");
    lua_pushlstring(L, game.title_id.data(), game.title_id.size());
    lua_setfield(L, table, "title_id");
    lua_pushboolean(L, game.identified ? 1 : 0);
    lua_setfield(L, table, "identified");
    lua_pushlstring(L, game.cover.data(), game.cover.size());
    lua_setfield(L, table, "cover");
    lua_newtable(L);
    const int ids = lua_gettop(L);
    for (const auto& [key, value] : game.ids) {
        lua_pushlstring(L, value.data(), value.size());
        lua_setfield(L, ids, key.c_str());
    }
    lua_setfield(L, table, "ids");
    lua_newtable(L);
    const int files = lua_gettop(L);
    for (std::size_t i = 0; i < game.files.size(); ++i) {
        PushFile(L, game.files[i]);
        lua_rawseti(L, files, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, table, "files");
}

void ReadIds(lua_State* L, int table, std::map<std::string, std::string>* ids) {
    RawField(L, table, "ids");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    const int ids_table = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, ids_table) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            size_t key_size = 0;
            size_t value_size = 0;
            const char* key = lua_tolstring(L, -2, &key_size);
            const char* value = lua_tolstring(L, -1, &value_size);
            (*ids)[std::string(key, key_size)] = std::string(value, value_size);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

void ReadFiles(lua_State* L, int table, std::vector<SourceFile>* files) {
    RawField(L, table, "files");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    const int files_table = lua_gettop(L);
    const lua_Unsigned count = lua_rawlen(L, files_table);
    for (lua_Unsigned i = 1; i <= count; ++i) {
        lua_rawgeti(L, files_table, static_cast<lua_Integer>(i));
        if (lua_istable(L, -1)) {
            const int file_table = lua_gettop(L);
            SourceFile file;
            file.id = FieldString(L, file_table, "id");
            file.name = FieldString(L, file_table, "name");
            file.size = FieldUInt(L, file_table, "size");
            const std::string kind = FieldString(L, file_table, "kind");
            if (kind == "update") file.kind = FileKind::update;
            else if (kind == "dlc") file.kind = FileKind::dlc;
            else file.kind = FileKind::game;
            RawField(L, file_table, "hash");
            if (lua_istable(L, -1)) {
                const int hash_table = lua_gettop(L);
                lua_pushnil(L);
                while (lua_next(L, hash_table) != 0) {
                    if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING &&
                        file.hash_algorithm == HashAlgorithm::none) {
                        size_t key_size = 0;
                        size_t value_size = 0;
                        const char* key = lua_tolstring(L, -2, &key_size);
                        const char* value = lua_tolstring(L, -1, &value_size);
                        const HashAlgorithm algorithm = ParseHashAlgorithm(std::string_view(key, key_size));
                        if (algorithm != HashAlgorithm::none) {
                            file.hash_algorithm = algorithm;
                            file.hash.assign(value, value_size);
                        }
                    }
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
            files->push_back(std::move(file));
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

void ReadGames(lua_State* L, int table, std::vector<SourceGame>* games) {
    const lua_Unsigned count = lua_rawlen(L, table);
    for (lua_Unsigned i = 1; i <= count; ++i) {
        lua_rawgeti(L, table, static_cast<lua_Integer>(i));
        if (lua_istable(L, -1)) {
            const int game_table = lua_gettop(L);
            SourceGame game;
            game.id = FieldString(L, game_table, "id");
            game.name = FieldString(L, game_table, "name");
            game.title_id = FieldString(L, game_table, "title_id");
            game.identified = FieldBool(L, game_table, "identified");
            game.cover = FieldString(L, game_table, "cover");
            ReadIds(L, game_table, &game.ids);
            ReadFiles(L, game_table, &game.files);
            games->push_back(std::move(game));
        }
        lua_pop(L, 1);
    }
}

bool LuaToJson(lua_State* L, int index, nlohmann::json* out, int depth, std::string* error) {
    if (depth > 100) {
        *error = "json.encode: the table is nested too deep";
        return false;
    }
    switch (lua_type(L, index)) {
    case LUA_TNIL:
        *out = nullptr;
        return true;
    case LUA_TBOOLEAN:
        *out = lua_toboolean(L, index) != 0;
        return true;
    case LUA_TNUMBER:
        if (lua_isinteger(L, index)) *out = static_cast<std::int64_t>(lua_tointeger(L, index));
        else *out = static_cast<double>(lua_tonumber(L, index));
        return true;
    case LUA_TSTRING: {
        size_t size = 0;
        const char* text = lua_tolstring(L, index, &size);
        *out = std::string(text, size);
        return true;
    }
    case LUA_TTABLE: {
        bool array = true;
        lua_Integer count = 0;
        lua_Integer max = 0;
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            if (!lua_isinteger(L, -2)) {
                array = false;
                lua_pop(L, 2);
                break;
            }
            const lua_Integer key = lua_tointeger(L, -2);
            if (key < 1) {
                array = false;
                lua_pop(L, 2);
                break;
            }
            ++count;
            if (key > max) max = key;
            lua_pop(L, 1);
        }
        if (array && count > 0 && max == count) {
            nlohmann::json list = nlohmann::json::array();
            for (lua_Integer i = 1; i <= max; ++i) {
                lua_rawgeti(L, index, i);
                nlohmann::json item;
                const bool ok = LuaToJson(L, lua_gettop(L), &item, depth + 1, error);
                lua_pop(L, 1);
                if (!ok) return false;
                list.push_back(std::move(item));
            }
            *out = std::move(list);
            return true;
        }
        nlohmann::json object = nlohmann::json::object();
        const int table = lua_absindex(L, index);
        lua_pushnil(L);
        while (lua_next(L, table) != 0) {
            const int value_index = lua_gettop(L);
            lua_pushvalue(L, -2);
            std::string key;
            const int key_type = lua_type(L, -1);
            if (key_type == LUA_TSTRING) {
                size_t size = 0;
                const char* text = lua_tolstring(L, -1, &size);
                key.assign(text, size);
            } else if (key_type == LUA_TNUMBER && lua_isinteger(L, -1)) {
                key = std::to_string(lua_tointeger(L, -1));
            } else {
                lua_pop(L, 2);
                lua_pop(L, 1);
                *error = "json.encode: a table key must be a string";
                return false;
            }
            lua_pop(L, 1);
            nlohmann::json value;
            const bool ok = LuaToJson(L, value_index, &value, depth + 1, error);
            lua_pop(L, 1);
            if (!ok) {
                lua_pop(L, 1);
                return false;
            }
            object[key] = std::move(value);
        }
        *out = std::move(object);
        return true;
    }
    default:
        *error = "json.encode: cannot encode this value";
        return false;
    }
}

void PushJson(lua_State* L, const nlohmann::json& value, int depth) {
    if (depth > 100) {
        lua_pushnil(L);
        return;
    }
    if (value.is_null()) {
        lua_pushnil(L);
    } else if (value.is_boolean()) {
        lua_pushboolean(L, value.get<bool>() ? 1 : 0);
    } else if (value.is_number_unsigned()) {
        lua_pushinteger(L, static_cast<lua_Integer>(value.get<std::uint64_t>()));
    } else if (value.is_number_integer()) {
        lua_pushinteger(L, static_cast<lua_Integer>(value.get<std::int64_t>()));
    } else if (value.is_number_float()) {
        lua_pushnumber(L, static_cast<lua_Number>(value.get<double>()));
    } else if (value.is_string()) {
        const std::string& text = value.get_ref<const std::string&>();
        lua_pushlstring(L, text.data(), text.size());
    } else if (value.is_array()) {
        lua_newtable(L);
        const int table = lua_gettop(L);
        lua_Integer i = 1;
        for (const auto& item : value) {
            PushJson(L, item, depth + 1);
            lua_rawseti(L, table, i++);
        }
    } else if (value.is_object()) {
        lua_newtable(L);
        const int table = lua_gettop(L);
        for (auto it = value.begin(); it != value.end(); ++it) {
            lua_pushlstring(L, it.key().data(), it.key().size());
            PushJson(L, it.value(), depth + 1);
            lua_rawset(L, table);
        }
    } else {
        lua_pushnil(L);
    }
}

void OpenSandbox(lua_State* L);

int SandboxLoad(lua_State* L) {
    const int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    if (nargs >= 1) {
        if (nargs < 2) lua_pushnil(L);
        if (nargs >= 3) {
            lua_pushliteral(L, "t");
            lua_replace(L, 4);
        } else {
            lua_pushliteral(L, "t");
        }
        const int pass = nargs >= 4 ? 4 : 3;
        lua_settop(L, pass + 1);
        lua_call(L, pass, LUA_MULTRET);
        return lua_gettop(L);
    }
    lua_call(L, 0, LUA_MULTRET);
    return lua_gettop(L);
}

int OutRestart(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    if (lua_gettop(L) < 1) return FailText(L, ctx, "out:restart needs the download handle");
    void* data = luaL_testudata(L, 1, kOutMeta);
    DownloadOut* out = data != nullptr ? *static_cast<DownloadOut**>(data) : nullptr;
    if (out == nullptr || out->ctx != ctx) return FailText(L, ctx, "the download handle is not valid");
    out->restart_pending = true;
    lua_pushboolean(L, 1);
    return 1;
}

int HostLog(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING && lua_type(L, 1) != LUA_TNUMBER)
        return FailText(L, ctx, "log needs text");
    size_t size = 0;
    const char* text = lua_tolstring(L, 1, &size);
    std::string line(text, size);
    for (char& c : line) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    line = ctx->config->Mask(ctx->config->source_name + ": " + line);
    std::fprintf(stderr, "[remote] %s\n", line.c_str());
    std::fflush(stderr);
    lua_pushboolean(L, 1);
    return 1;
}

int HostStopped(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    bool stopped = false;
    if (ctx->op == CallContext::Op::Fetch) {
        if (ctx->receiver != nullptr) stopped = ctx->receiver->stopped();
    } else if (ctx->stopped) {
        stopped = ctx->stopped();
    }
    lua_pushboolean(L, stopped ? 1 : 0);
    return 1;
}

bool ReadHeaders(lua_State* L, int table, std::vector<std::string>* lines, std::string* error) {
    const int base = lua_gettop(L);
    RawField(L, table, "headers");
    if (lua_isnil(L, -1)) {
        lua_settop(L, base);
        return true;
    }
    if (!lua_istable(L, -1)) {
        lua_settop(L, base);
        *error = "headers must be a table of strings";
        return false;
    }
    const int headers = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, headers) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING || lua_type(L, -1) != LUA_TSTRING) {
            lua_settop(L, base);
            *error = "headers must be a table of strings";
            return false;
        }
        size_t key_size = 0;
        size_t value_size = 0;
        const char* key = lua_tolstring(L, -2, &key_size);
        const char* value = lua_tolstring(L, -1, &value_size);
        if (key_size == 0 || std::string_view(key, key_size).find_first_of("\r\n") != std::string_view::npos ||
            std::string_view(value, value_size).find_first_of("\r\n") != std::string_view::npos) {
            lua_settop(L, base);
            *error = "a header is not valid";
            return false;
        }
        lines->emplace_back(key, key_size);
        lines->back() += ": ";
        lines->back().append(value, value_size);
        lua_pop(L, 1);
    }
    lua_settop(L, base);
    return true;
}

bool ReadGetOptions(lua_State* L, int options, CallContext* ctx, std::uint64_t* offset,
                    std::vector<std::string>* headers, DownloadOut** out, std::string* error) {
    *offset = 0;
    *out = nullptr;
    if (lua_isnoneornil(L, options)) return true;
    if (!lua_istable(L, options)) {
        *error = "the options must be a table";
        return false;
    }
    const int table = lua_absindex(L, options);
    const int base = lua_gettop(L);
    RawField(L, table, "offset");
    if (!lua_isnil(L, -1)) {
        if (lua_isinteger(L, -1)) {
            const lua_Integer value = lua_tointeger(L, -1);
            if (value < 0) {
                lua_settop(L, base);
                *error = "offset must not be negative";
                return false;
            }
            *offset = static_cast<std::uint64_t>(value);
        } else if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Number value = lua_tonumber(L, -1);
            if (!(value >= 0) || !std::isfinite(static_cast<double>(value))) {
                lua_settop(L, base);
                *error = "offset must not be negative";
                return false;
            }
            *offset = static_cast<std::uint64_t>(value);
        } else {
            lua_settop(L, base);
            *error = "offset must be a number";
            return false;
        }
    }
    lua_settop(L, base);
    if (!ReadHeaders(L, table, headers, error)) return false;
    RawField(L, table, "to");
    if (!lua_isnil(L, -1)) {
        void* data = luaL_testudata(L, -1, kOutMeta);
        DownloadOut* handle = data != nullptr ? *static_cast<DownloadOut**>(data) : nullptr;
        if (handle == nullptr || handle->ctx != ctx) {
            lua_settop(L, base);
            *error = "the download handle is not valid";
            return false;
        }
        *out = handle;
    }
    lua_settop(L, base);
    return true;
}

bool ReadHeadOptions(lua_State* L, int options, std::vector<std::string>* headers, std::string* error) {
    if (lua_isnoneornil(L, options)) return true;
    if (!lua_istable(L, options)) {
        *error = "the options must be a table";
        return false;
    }
    return ReadHeaders(L, lua_absindex(L, options), headers, error);
}

struct HttpState {
    CallContext* ctx = nullptr;
    DownloadOut* out = nullptr;
    bool to_out = false;
    std::uint64_t offset = 0;
    bool deliver = false;
    bool failed = false;
    bool too_large = false;
    std::string body;
    std::string error;
};

int OnHttpBegin(void* user, int status, std::uint64_t length) {
    (void)length;
    HttpState* state = static_cast<HttpState*>(user);
    std::string reason;
    if (!TickCall(*state->ctx, &reason)) return 0;
    if (state->to_out) {
        if (status == 200 || status == 206) {
            state->deliver = true;
            if (status == 200 && state->offset > 0 && state->out != nullptr)
                state->out->restart_pending = true;
        } else {
            state->deliver = false;
        }
    }
    return 1;
}

int OnHttpSink(void* user, const void* data, std::size_t size) {
    HttpState* state = static_cast<HttpState*>(user);
    if (state->to_out) {
        if (!state->deliver || state->out == nullptr) return 1;
        std::string error;
        if (!DeliverToOut(*state->out, false, data, size, &error)) {
            state->failed = true;
            state->error = error;
            return 0;
        }
        return 1;
    }
    if (size > kMaxResponse || state->body.size() > kMaxResponse - size) {
        state->too_large = true;
        return 0;
    }
    state->body.append(static_cast<const char*>(data), size);
    if (state->ctx->op == CallContext::Op::Fetch) state->ctx->last_progress = Clock::now();
    return 1;
}

int OnHttpStop(void* user) {
    HttpState* state = static_cast<HttpState*>(user);
    std::string reason;
    if (!TickCall(*state->ctx, &reason)) return 1;
    return 0;
}

bool ApplyListTimeout(lua_State* L, CallContext& ctx, remote_http_request* request, int* failed_result) {
    if (ctx.op == CallContext::Op::Fetch) return true;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ctx.started).count();
    const auto remaining = ctx.time_limit.count() - elapsed;
    if (remaining <= 0) {
        ctx.failure = "time limit";
        ArmHook(ctx);
        *failed_result = FailText(L, &ctx, ctx.failure);
        return false;
    }
    const long long clamped = std::min<long long>(remaining, 2147483647LL);
    request->timeout_ms = static_cast<long>(clamped < 1 ? 1 : clamped);
    return true;
}

std::string HttpErrorMessage(const HttpState& state, const remote_http_result& result) {
    if (state.too_large) return "the answer is larger than the memory limit";
    if (!state.ctx->failure.empty()) return state.ctx->failure;
    if (state.failed && !state.error.empty()) return state.error;
    if (result.error[0] != '\0') return result.error;
    return "the request failed";
}

int HttpGet(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING) return FailText(L, ctx, "http.get needs a URL");
    size_t url_size = 0;
    const char* url_text = lua_tolstring(L, 1, &url_size);
    const std::string url(url_text, url_size);
    std::uint64_t offset = 0;
    std::vector<std::string> headers;
    DownloadOut* out = nullptr;
    std::string error;
    if (!ReadGetOptions(L, 2, ctx, &offset, &headers, &out, &error)) return FailText(L, ctx, error);
    HttpState state;
    state.ctx = ctx;
    state.out = out;
    state.to_out = out != nullptr;
    state.offset = offset;
    std::vector<const char*> header_ptrs;
    header_ptrs.reserve(headers.size());
    for (const std::string& line : headers) header_ptrs.push_back(line.c_str());
    remote_http_request request{};
    request.url = url.c_str();
    request.raw = 1;
    request.resume_from = offset;
    request.headers = header_ptrs.empty() ? nullptr : header_ptrs.data();
    request.header_count = header_ptrs.size();
    request.begin = OnHttpBegin;
    request.sink = OnHttpSink;
    request.stop = OnHttpStop;
    request.user = &state;
    int failure_result = 0;
    if (!ApplyListTimeout(L, *ctx, &request, &failure_result)) return failure_result;
    remote_http_result result{};
    const int rc = remote_http_run(&request, &result);
    if (rc != 0) return FailText(L, ctx, HttpErrorMessage(state, result));
    if (!ctx->failure.empty()) return FailText(L, ctx, ctx->failure);
    if (state.failed) return FailText(L, ctx, state.error);
    lua_pushinteger(L, result.status);
    if (state.to_out) lua_pushnil(L);
    else lua_pushlstring(L, state.body.data(), state.body.size());
    return 2;
}

int HttpHead(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING) return FailText(L, ctx, "http.head needs a URL");
    size_t url_size = 0;
    const char* url_text = lua_tolstring(L, 1, &url_size);
    const std::string url(url_text, url_size);
    std::vector<std::string> headers;
    std::string error;
    if (!ReadHeadOptions(L, 2, &headers, &error)) return FailText(L, ctx, error);
    HttpState state;
    state.ctx = ctx;
    std::vector<const char*> header_ptrs;
    header_ptrs.reserve(headers.size());
    for (const std::string& line : headers) header_ptrs.push_back(line.c_str());
    remote_http_request request{};
    request.url = url.c_str();
    request.raw = 1;
    request.method = "HEAD";
    request.headers = header_ptrs.empty() ? nullptr : header_ptrs.data();
    request.header_count = header_ptrs.size();
    request.begin = OnHttpBegin;
    request.sink = OnHttpSink;
    request.stop = OnHttpStop;
    request.user = &state;
    int failure_result = 0;
    if (!ApplyListTimeout(L, *ctx, &request, &failure_result)) return failure_result;
    remote_http_result result{};
    const int rc = remote_http_run(&request, &result);
    if (rc != 0) return FailText(L, ctx, HttpErrorMessage(state, result));
    if (!ctx->failure.empty()) return FailText(L, ctx, ctx->failure);
    lua_pushinteger(L, result.status);
    lua_pushinteger(L, static_cast<lua_Integer>(result.length));
    return 2;
}

const FtpLogin kFtpDefaultLogin{"anonymous", "anonymous@"};

struct RemoteCallOptions {
    FtpLogin login;
    std::uint64_t offset = 0;
    DownloadOut* out = nullptr;
};

using FolderLister = bool (*)(const std::string&, const FtpLogin&, const FtpTick&, std::vector<FtpEntry>*,
                              std::string*);
using FileReader = bool (*)(const std::string&, const FtpLogin&, std::uint64_t, const FtpTick&, const FtpSink&,
                            std::string*);

std::string ScrubPassword(std::string text, const std::string& password) {
    if (password.empty()) return text;
    std::size_t at = 0;
    while ((at = text.find(password, at)) != std::string::npos) {
        text.replace(at, password.size(), "***");
        at += 3;
    }
    return text;
}

int RemoteFail(lua_State* L, const CallContext* ctx, const RemoteCallOptions& options, const std::string& message) {
    return FailText(L, ctx, ScrubPassword(message, options.login.password));
}

bool ReadTextOption(lua_State* L, int table, const char* key, std::string* value, std::string* error) {
    RawField(L, table, key);
    bool ok = true;
    if (lua_type(L, -1) == LUA_TSTRING) {
        ReadStringValue(L, -1, value);
    } else if (!lua_isnil(L, -1)) {
        *error = std::string(key) + " must be text";
        ok = false;
    }
    lua_pop(L, 1);
    return ok;
}

bool ReadRemoteOptions(lua_State* L, int options_index, CallContext* ctx, RemoteCallOptions* options, std::string* error) {
    if (lua_isnoneornil(L, options_index)) return true;
    if (!lua_istable(L, options_index)) {
        *error = "the options must be a table";
        return false;
    }
    const int table = lua_absindex(L, options_index);
    if (!ReadTextOption(L, table, "user", &options->login.user, error)) return false;
    if (!ReadTextOption(L, table, "password", &options->login.password, error)) return false;
    RawField(L, table, "offset");
    if (!lua_isnil(L, -1)) {
        int is_number = 0;
        const lua_Integer value = lua_tointegerx(L, -1, &is_number);
        if (!is_number || value < 0) {
            lua_pop(L, 1);
            *error = "offset must be a whole number, not negative";
            return false;
        }
        options->offset = static_cast<std::uint64_t>(value);
    }
    lua_pop(L, 1);
    RawField(L, table, "to");
    if (!lua_isnil(L, -1)) {
        void* data = luaL_testudata(L, -1, kOutMeta);
        DownloadOut* handle = data != nullptr ? *static_cast<DownloadOut**>(data) : nullptr;
        if (handle == nullptr || handle->ctx != ctx) {
            lua_pop(L, 1);
            *error = "the download handle is not valid";
            return false;
        }
        options->out = handle;
    }
    lua_pop(L, 1);
    return true;
}

int ListCall(lua_State* L, const char* name, FolderLister lister, const FtpLogin& default_login) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING) return FailText(L, ctx, std::string(name) + " needs a URL");
    size_t url_size = 0;
    const char* url_text = lua_tolstring(L, 1, &url_size);
    const std::string url(url_text, url_size);
    RemoteCallOptions options;
    options.login = default_login;
    std::string error;
    if (!ReadRemoteOptions(L, 2, ctx, &options, &error)) return FailText(L, ctx, error);
    const FtpTick tick = [ctx](std::string* reason) { return TickCall(*ctx, reason); };
    std::vector<FtpEntry> entries;
    if (!lister(url, options.login, tick, &entries, &error)) return RemoteFail(L, ctx, options, error);
    if (!ctx->failure.empty()) return RemoteFail(L, ctx, options, ctx->failure);
    lua_createtable(L, static_cast<int>(entries.size()), 0);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, entries[i].name.data(), entries[i].name.size());
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, static_cast<lua_Integer>(entries[i].size));
        lua_setfield(L, -2, "size");
        lua_pushboolean(L, entries[i].dir ? 1 : 0);
        lua_setfield(L, -2, "dir");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int ReadCall(lua_State* L, const char* name, FileReader reader, const FtpLogin& default_login) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING) return FailText(L, ctx, std::string(name) + " needs a URL");
    size_t url_size = 0;
    const char* url_text = lua_tolstring(L, 1, &url_size);
    const std::string url(url_text, url_size);
    RemoteCallOptions options;
    options.login = default_login;
    std::string error;
    if (!ReadRemoteOptions(L, 2, ctx, &options, &error)) return FailText(L, ctx, error);
    const FtpTick tick = [ctx](std::string* reason) { return TickCall(*ctx, reason); };
    std::string body;
    const FtpSink sink = [ctx, &options, &body](const void* data, std::size_t size, std::string* sink_error) {
        if (options.out != nullptr) return DeliverToOut(*options.out, false, data, size, sink_error);
        if (size > kMaxResponse || body.size() > kMaxResponse - size) {
            *sink_error = "the answer is larger than the memory limit";
            return false;
        }
        body.append(static_cast<const char*>(data), size);
        if (ctx->op == CallContext::Op::Fetch) ctx->last_progress = Clock::now();
        return true;
    };
    if (!reader(url, options.login, options.offset, tick, sink, &error)) return RemoteFail(L, ctx, options, error);
    if (!ctx->failure.empty()) return RemoteFail(L, ctx, options, ctx->failure);
    if (options.out != nullptr) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushlstring(L, body.data(), body.size());
    return 1;
}

int FtpListCall(lua_State* L) { return ListCall(L, "ftp.list", FtpListFolder, kFtpDefaultLogin); }
int FtpReadCall(lua_State* L) { return ReadCall(L, "ftp.read", FtpReadFile, kFtpDefaultLogin); }
int SmbListCall(lua_State* L) { return ListCall(L, "smb.list", SmbListFolder, FtpLogin{}); }
int SmbReadCall(lua_State* L) { return ReadCall(L, "smb.read", SmbReadFile, FtpLogin{}); }

int JsonEncode(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    nlohmann::json value;
    std::string error;
    try {
        if (!LuaToJson(L, 1, &value, 0, &error)) return FailText(L, ctx, error);
        const std::string text = value.dump();
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    } catch (const std::exception& exception) {
        return FailText(L, ctx, std::string("json.encode failed: ") + exception.what());
    }
}

int JsonDecode(lua_State* L) {
    CallContext* ctx = ContextOf(L);
    if (lua_type(L, 1) != LUA_TSTRING) return FailText(L, ctx, "json.decode needs text");
    size_t size = 0;
    const char* text = lua_tolstring(L, 1, &size);
    try {
        nlohmann::json value = nlohmann::json::parse(text, text + size, nullptr, false);
        if (value.is_discarded()) return FailText(L, ctx, "json.decode: invalid JSON");
        PushJson(L, value, 0);
        return 1;
    } catch (const std::exception& exception) {
        return FailText(L, ctx, std::string("json.decode failed: ") + exception.what());
    }
}

bool BridgeDeliver(void* context, int out_index, bool from_start, const void* data, std::size_t size,
                   std::string* error) {
    CallContext* ctx = static_cast<CallContext*>(context);
    if (ctx == nullptr || ctx->state == nullptr || out_index < 1 || out_index > lua_gettop(ctx->state)) {
        if (error != nullptr) *error = "the download handle is not valid";
        return false;
    }
    void* raw = luaL_testudata(ctx->state, out_index, kOutMeta);
    DownloadOut* out = raw != nullptr ? *static_cast<DownloadOut**>(raw) : nullptr;
    if (out == nullptr || out->ctx != ctx) {
        if (error != nullptr) *error = "the download handle is not valid";
        return false;
    }
    return DeliverToOut(*out, from_start, data, size, error);
}

bool BridgeRestart(void* context, int out_index, std::string* error) {
    CallContext* ctx = static_cast<CallContext*>(context);
    if (ctx == nullptr || ctx->state == nullptr || out_index < 1 || out_index > lua_gettop(ctx->state)) {
        if (error != nullptr) *error = "the download handle is not valid";
        return false;
    }
    void* raw = luaL_testudata(ctx->state, out_index, kOutMeta);
    DownloadOut* out = raw != nullptr ? *static_cast<DownloadOut**>(raw) : nullptr;
    if (out == nullptr || out->ctx != ctx) {
        if (error != nullptr) *error = "the download handle is not valid";
        return false;
    }
    out->restart_pending = true;
    return true;
}

bool BridgeTick(void* context, std::string* error) {
    CallContext* ctx = static_cast<CallContext*>(context);
    if (ctx == nullptr) {
        if (error != nullptr) *error = "the call is not running";
        return false;
    }
    return TickCall(*ctx, error);
}

struct StateGuard {
    MemoryState memory{};
    lua_State* state = nullptr;
    StateGuard() = default;
    StateGuard(const StateGuard&) = delete;
    StateGuard& operator=(const StateGuard&) = delete;
    ~StateGuard() {
        if (state != nullptr) lua_close(state);
    }
};

void OpenSandbox(lua_State* L) {
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 1);
    const char* removed[] = {"dofile", "loadfile", "io", "os", "package", "debug", "require", "coroutine"};
    for (const char* name : removed) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    lua_getglobal(L, "load");
    if (lua_isfunction(L, -1)) {
        lua_pushcclosure(L, SandboxLoad, 1);
        lua_setglobal(L, "load");
    } else {
        lua_pop(L, 1);
        lua_pushcfunction(L, SandboxLoad);
        lua_setglobal(L, "load");
    }
    lua_newtable(L);
    lua_pushcfunction(L, HttpGet);
    lua_setfield(L, -2, "get");
    lua_pushcfunction(L, HttpHead);
    lua_setfield(L, -2, "head");
    lua_setglobal(L, "http");
    if (CatalogFtpReadEnabled()) {
        lua_newtable(L);
        lua_pushcfunction(L, FtpListCall);
        lua_setfield(L, -2, "list");
        lua_pushcfunction(L, FtpReadCall);
        lua_setfield(L, -2, "read");
        lua_setglobal(L, "ftp");
    }
    if (CatalogSmbReadEnabled()) {
        lua_newtable(L);
        lua_pushcfunction(L, SmbListCall);
        lua_setfield(L, -2, "list");
        lua_pushcfunction(L, SmbReadCall);
        lua_setfield(L, -2, "read");
        lua_setglobal(L, "smb");
    }
    lua_newtable(L);
    lua_pushcfunction(L, JsonEncode);
    lua_setfield(L, -2, "encode");
    lua_pushcfunction(L, JsonDecode);
    lua_setfield(L, -2, "decode");
    lua_setglobal(L, "json");
    lua_pushcfunction(L, HostLog);
    lua_setglobal(L, "log");
    lua_pushcfunction(L, HostStopped);
    lua_setglobal(L, "stopped");
    luaL_newmetatable(L, kOutMeta);
    lua_pushcfunction(L, OutRestart);
    lua_setfield(L, -2, "restart");
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
}

int InvokeTrampoline(lua_State* L);

int kInvokeMarker = 0;

bool OpenCallState(StateGuard* guard, CallContext* ctx, std::string* error) {
    guard->state = lua_newstate(LuaAlloc, &guard->memory);
    if (guard->state == nullptr) {
        *error = "not enough memory";
        return false;
    }
    lua_State* L = guard->state;
    ctx->state = L;
    *static_cast<CallContext**>(lua_getextraspace(L)) = ctx;
    OpenSandbox(L);
    lua_pushcfunction(L, InvokeTrampoline);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kInvokeMarker);
    ctx->bridge.context = ctx;
    ctx->bridge.deliver = BridgeDeliver;
    ctx->bridge.restart = BridgeRestart;
    ctx->bridge.tick = BridgeTick;
    LuaHostInstall install = nullptr;
    {
        const std::lock_guard lock(g_install_lock);
        install = g_install;
    }
    if (install != nullptr) install(L, &ctx->bridge);
    lua_sethook(L, Hook, LUA_MASKCOUNT, kHookCount);
    return true;
}

std::string PopLuaError(lua_State* L, CallContext& ctx) {
    std::string text;
    if (lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER) {
        size_t size = 0;
        const char* message = lua_tolstring(L, -1, &size);
        if (message != nullptr) text.assign(message, size);
    }
    lua_pop(L, 1);
    if (!ctx.failure.empty()) return ctx.failure;
    if (text.empty()) return "the script failed";
    return text;
}

std::string ResultError(lua_State* L, int index, const CallContext& ctx, const char* fallback) {
    if (!ctx.failure.empty()) return ctx.failure;
    if (index > 0 && lua_gettop(L) >= index &&
        (lua_type(L, index) == LUA_TSTRING || lua_type(L, index) == LUA_TNUMBER)) {
        size_t size = 0;
        const char* message = lua_tolstring(L, index, &size);
        if (message != nullptr && size > 0) return std::string(message, size);
    }
    return fallback;
}

std::string FailureError(const CallContext& ctx, const std::string& text) {
    if (!ctx.failure.empty()) return ctx.failure;
    if (text.empty()) return "the script failed";
    return text;
}

bool LoadEntry(lua_State* L, const Config& config, CallContext& ctx, std::string* error) {
    const std::string chunk = "@" + config.manifest.entry;
    int status = luaL_loadbufferx(L, config.script.data(), config.script.size(), chunk.c_str(), "t");
    if (status != LUA_OK) {
        *error = PopLuaError(L, ctx);
        return false;
    }
    status = lua_pcall(L, 0, 1, 0);
    if (status != LUA_OK) {
        *error = PopLuaError(L, ctx);
        return false;
    }
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        *error = "catalog script must return a table";
        return false;
    }
    if (!ctx.failure.empty()) {
        *error = ctx.failure;
        return false;
    }
    return true;
}

struct InvokeRequest {
    const Config* config = nullptr;
    const char* name = "";
    const SourceGame* game = nullptr;
    const SourceFile* file = nullptr;
    const DownloadOut* out = nullptr;
    bool has_game = false;
    bool has_file = false;
    bool has_offset = false;
    bool has_out = false;
    std::uint64_t offset = 0;
};

int InvokeTrampoline(lua_State* L) {
    InvokeRequest* request = static_cast<InvokeRequest*>(lua_touserdata(L, 2));
    if (request == nullptr) {
        lua_pushnil(L);
        lua_pushliteral(L, "the call is not valid");
        return 2;
    }
    lua_pushstring(L, request->name);
    lua_rawget(L, 1);
    if (!lua_isfunction(L, -1)) {
        lua_pushnil(L);
        lua_pushfstring(L, "catalog script has no %s function", request->name);
        return 2;
    }
    int nargs = 0;
    PushSettings(L, request->config->settings);
    ++nargs;
    if (request->has_game) {
        PushGame(L, *request->game);
        ++nargs;
    }
    if (request->has_file) {
        PushFile(L, *request->file);
        ++nargs;
    }
    if (request->has_offset) {
        lua_pushinteger(L, static_cast<lua_Integer>(request->offset));
        ++nargs;
    }
    if (request->has_out) {
        void* raw = lua_newuserdatauv(L, sizeof(DownloadOut*), 0);
        *static_cast<DownloadOut**>(raw) = const_cast<DownloadOut*>(request->out);
        luaL_setmetatable(L, kOutMeta);
        ++nargs;
    }
    lua_call(L, nargs, LUA_MULTRET);
    return lua_gettop(L) - 2;
}

int InvokeListOrCover(lua_State* L, const Config& config, CallContext& ctx, InvokeRequest* request,
                      std::string* error) {
    lua_pushlightuserdata(L, &kInvokeMarker);
    lua_rawget(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 1);
    lua_pushlightuserdata(L, request);
    const int status = lua_pcall(L, 2, LUA_MULTRET, 0);
    if (status != LUA_OK) {
        *error = PopLuaError(L, ctx);
        *error = FailureError(ctx, *error);
        return -1;
    }
    if (!ctx.failure.empty()) {
        *error = ctx.failure;
        return -1;
    }
    (void)config;
    return lua_gettop(L) - 1;
}

class LuaSource final : public Source {
  public:
    explicit LuaSource(Config config) : config_(std::move(config)) {}

    std::string address() const override { return config_.address_text; }

    bool list(std::vector<SourceGame>* games, std::string* error, const Stopped& stopped) override {
        CallContext ctx;
        ctx.config = &config_;
        ctx.op = CallContext::Op::List;
        ctx.stopped = stopped;
        const LuaCatalogLimits limits = CurrentLuaCatalogLimits();
        ctx.time_limit = limits.list;
        ctx.instruction_limit = limits.instructions;
        ctx.started = ctx.last_progress = Clock::now();
        StateGuard guard;
        std::string err;
        if (!OpenCallState(&guard, &ctx, &err)) {
            if (error != nullptr) *error = config_.Mask(err);
            return false;
        }
        if (!LoadEntry(guard.state, config_, ctx, &err)) {
            if (error != nullptr) *error = config_.Mask(FailureError(ctx, err));
            return false;
        }
        InvokeRequest request;
        request.config = &config_;
        request.name = "list";
        const int result_count = InvokeListOrCover(guard.state, config_, ctx, &request, &err);
        if (result_count < 0) {
            if (error != nullptr) *error = config_.Mask(err);
            return false;
        }
        lua_State* L = guard.state;
        if (result_count < 1 || lua_toboolean(L, 2) == 0) {
            const std::string message = ResultError(L, result_count >= 2 ? 3 : 0, ctx, "list failed");
            if (error != nullptr) *error = config_.Mask(message);
            return false;
        }
        if (!lua_istable(L, 2)) {
            if (error != nullptr) *error = config_.Mask("list must return a table");
            return false;
        }
        std::vector<SourceGame> found;
        ReadGames(L, 2, &found);
        if (!ctx.failure.empty()) {
            if (error != nullptr) *error = config_.Mask(ctx.failure);
            return false;
        }
        if (games != nullptr) *games = std::move(found);
        return true;
    }

    bool cover(const SourceGame& game, std::string* picture, const Stopped& stopped) override {
        CallContext ctx;
        ctx.config = &config_;
        ctx.op = CallContext::Op::Cover;
        ctx.stopped = stopped;
        const LuaCatalogLimits limits = CurrentLuaCatalogLimits();
        ctx.time_limit = limits.cover;
        ctx.instruction_limit = limits.instructions;
        ctx.started = ctx.last_progress = Clock::now();
        StateGuard guard;
        std::string err;
        if (picture == nullptr) return false;
        if (!OpenCallState(&guard, &ctx, &err)) return false;
        if (!LoadEntry(guard.state, config_, ctx, &err)) return false;
        InvokeRequest request;
        request.config = &config_;
        request.name = "cover";
        request.game = &game;
        request.has_game = true;
        const int result_count = InvokeListOrCover(guard.state, config_, ctx, &request, &err);
        if (result_count < 0) return false;
        lua_State* L = guard.state;
        if (result_count < 1 || lua_type(L, 2) != LUA_TSTRING) return false;
        size_t size = 0;
        const char* data = lua_tolstring(L, 2, &size);
        if (data == nullptr || size == 0) return false;
        picture->assign(data, size);
        return true;
    }

    bool fetch(const SourceGame& game, const SourceFile& file, std::uint64_t offset, Receiver& receiver,
               std::string* error) override {
        CallContext ctx;
        ctx.config = &config_;
        ctx.op = CallContext::Op::Fetch;
        ctx.receiver = &receiver;
        const LuaCatalogLimits limits = CurrentLuaCatalogLimits();
        ctx.time_limit = limits.fetch;
        ctx.instruction_limit = limits.instructions;
        ctx.started = ctx.last_progress = Clock::now();
        DownloadOut out;
        out.ctx = &ctx;
        StateGuard guard;
        std::string err;
        if (!OpenCallState(&guard, &ctx, &err)) {
            if (error != nullptr) *error = config_.Mask(err);
            return false;
        }
        if (!LoadEntry(guard.state, config_, ctx, &err)) {
            if (error != nullptr) *error = config_.Mask(FailureError(ctx, err));
            return false;
        }
        InvokeRequest request;
        request.config = &config_;
        request.name = "fetch";
        request.game = &game;
        request.file = &file;
        request.out = &out;
        request.has_game = true;
        request.has_file = true;
        request.has_offset = true;
        request.has_out = true;
        request.offset = offset;
        const int result_count = InvokeListOrCover(guard.state, config_, ctx, &request, &err);
        if (result_count < 0) {
            if (error != nullptr) *error = config_.Mask(err);
            return false;
        }
        lua_State* L = guard.state;
        if (result_count < 1 || lua_toboolean(L, 2) == 0) {
            const std::string message = ResultError(L, result_count >= 2 ? 3 : 0, ctx, "fetch failed");
            if (error != nullptr) *error = config_.Mask(message);
            return false;
        }
        if (!ctx.failure.empty()) {
            if (error != nullptr) *error = config_.Mask(ctx.failure);
            return false;
        }
        return true;
    }

  private:
    Config config_;
};

class LuaCatalogAdapter final : public CatalogAdapter {
  public:
    std::unique_ptr<Source> open(const CatalogManifest& manifest, const nlohmann::json& settings,
                                 std::string* error) override {
        Config config;
        config.manifest = manifest;
        config.settings = settings;
        const std::string name = SettingText(settings, "name");
        config.source_name = name.empty() ? manifest.name : name;
        for (const CatalogSetting& setting : manifest.settings) {
            if (setting.type == SettingType::url) {
                config.address_text = SettingText(settings, setting.key);
                if (!config.address_text.empty()) break;
            }
        }
        if (config.address_text.empty()) config.address_text = manifest.name;
        for (const CatalogSetting& setting : manifest.settings) {
            if (setting.type != SettingType::secret) continue;
            const std::string secret = SettingText(settings, setting.key);
            if (!secret.empty() &&
                std::find(config.secrets.begin(), config.secrets.end(), secret) == config.secrets.end())
                config.secrets.push_back(secret);
        }
        std::sort(config.secrets.begin(), config.secrets.end(),
                  [](const std::string& a, const std::string& b) {
                      if (a.size() != b.size()) return a.size() > b.size();
                      return a < b;
                  });
        const std::string path = manifest.folder + "/" + manifest.entry;
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            if (error != nullptr) *error = config.Mask("the catalog script cannot be read");
            return nullptr;
        }
        config.script.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (in.bad()) {
            if (error != nullptr) *error = config.Mask("the catalog script cannot be read");
            return nullptr;
        }
        CallContext ctx;
        ctx.config = &config;
        ctx.op = CallContext::Op::List;
        const LuaCatalogLimits limits = CurrentLuaCatalogLimits();
        ctx.time_limit = limits.list;
        ctx.instruction_limit = limits.instructions;
        ctx.started = ctx.last_progress = Clock::now();
        StateGuard guard;
        std::string err;
        if (!OpenCallState(&guard, &ctx, &err)) {
            if (error != nullptr) *error = config.Mask(err);
            return nullptr;
        }
        if (!LoadEntry(guard.state, config, ctx, &err)) {
            if (error != nullptr) *error = config.Mask(FailureError(ctx, err));
            return nullptr;
        }
        const char* functions[] = {"list", "cover", "fetch"};
        for (const char* name_function : functions) {
            lua_pushstring(guard.state, name_function);
            lua_rawget(guard.state, 1);
            const bool present = lua_isfunction(guard.state, -1);
            lua_pop(guard.state, 1);
            if (!present) {
                if (error != nullptr)
                    *error = config.Mask(std::string("catalog script has no ") + name_function + " function");
                return nullptr;
            }
        }
        return std::make_unique<LuaSource>(std::move(config));
    }
};

LuaCatalogAdapter& Adapter() {
    static LuaCatalogAdapter adapter;
    return adapter;
}

} // namespace

void RegisterLuaCatalogAdapter() { RegisterCatalogAdapter("lua", &Adapter()); }

void SetLuaCatalogLimits(const LuaCatalogLimits& limits) {
    const std::lock_guard lock(g_limits_lock);
    g_limits = limits;
}

LuaCatalogLimits CurrentLuaCatalogLimits() {
    const std::lock_guard lock(g_limits_lock);
    return g_limits;
}

void SetLuaHostInstall(LuaHostInstall install) {
    const std::lock_guard lock(g_install_lock);
    g_install = install;
}

} // namespace Eden::Remote
