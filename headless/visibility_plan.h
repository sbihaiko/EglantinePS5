// SPDX-License-Identifier: GPL-3.0-or-later
// The game-to-tile resolver and the protection policy of the visibility plan (spec #195, issue #207).
// The resolver maps each matrix game to one home screen tile through forwarder metadata, the
// system or core and the ROM identity. The policy keeps protected apps visible. Both are pure
// functions; the inspect mode reads the files and prints the plan. No function here writes.
#pragma once
#include "visibility_matrix.h"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eden::VisibilityPlan {

// Runtime switch: unset, empty or "0" is off. The inspect mode reads it once at start.
inline constexpr const char* kSwitch = "EDEN_VISIBILITY_PLAN";
// The forwarder target: the EglantinePS5 app that a forwarder tile launches.
inline constexpr const char* kEmulatorTarget = "PPSA98515";
// The storage root alias of the game files folder roms/, used for a relative --rom path.
inline constexpr const char* kGameFilesAlias = "game-files";

// A storage root: a stable alias bound to the path it has now. Aliases do not change when a USB
// drive gets another number after a reboot; the catalog binds the alias to the new path.
struct StorageRoot {
    std::string alias;
    std::string path;
};

// "<alias>:<relative path>" for a ROM under a declared root, or empty when the ROM is unresolved.
// An absolute path must sit under a root on a path segment; a relative path belongs to game-files.
// Basename alone never gives an identity, so two games with one basename stay two games.
inline std::string RomIdentity(std::string_view rom, const std::vector<StorageRoot>& roots);

// The forwarder metadata of one home screen tile: the title ID, the target and the --rom argument.
struct TileRecord {
    std::string title_id;
    std::string target;
    std::string rom;
    std::string system_or_core;
};

// One game of the matrix with its ROM and system from the local catalog.
struct CatalogGame {
    std::string game_key;
    std::string system_or_core;
    std::string rom;
};

// A native PS5 (PPSA...) or PS4 (CUSA...) game of the local catalog, mapped by its title ID.
struct NativeGame {
    std::string game_key;
    std::string title_id;
};

// An explicit "tile <key> <title ID>" catalog line: the game key maps to the tile with that title ID,
// a forwarder tile or a native tile (issue #246).
struct TileLink {
    std::string game_key;
    std::string title_id;
};

enum class Status { mapped, unknown, ambiguous, reused };

struct GameRow {
    std::string game_key;
    Status status = Status::unknown;
    std::string title_id; // set only when mapped
};

struct TileRow {
    std::string title_id;
    Status status = Status::unknown;
    std::string game_key; // set only when mapped
    bool protected_app = false;
    bool native = false;
};

struct Mapping {
    std::vector<GameRow> games;
    std::vector<TileRow> tiles;
};

// Maps each game to one tile. A game and a tile map only when each has exactly one candidate on the
// other side. A title ID on two tiles reuses it, and both tiles are rejected. A game with a native
// title ID maps to it, unless a forwarder tile also matches the game, which makes the game ambiguous.
// A tile link maps its game to its title ID first: it wins over the ROM path match and over a native
// line of the same game, and it is never a reuse. A title ID named by two game keys, or a game key
// with two tile links, is ambiguous on both sides.
inline Mapping Resolve(const std::vector<TileRecord>& tiles, const std::vector<CatalogGame>& games,
                       const std::vector<StorageRoot>& roots,
                       const std::vector<NativeGame>& natives = {},
                       const std::vector<TileLink>& links = {});

struct ProtectedApp {
    std::string_view title_id;
    std::string_view category;
};

// Immutable local policy. Apps listed here stay visible for every user.
inline constexpr ProtectedApp kProtectedApps[] = {
    {"PPSA98515", "emulator"},
};

inline bool IsProtected(std::string_view title_id);

// Issue #255: with this switch on, read once at start, a protected app whose tile maps to a matrix game
// follows the matrix like any other tile. The batch still never hides it for every console user.
inline constexpr const char* kProtectedFollowSwitch = "EDEN_VISIBILITY_PROTECTED_FOLLOW";
// The plan reason of a protected app that keeps its tile visible whatever the matrix says.
inline constexpr const char* kProtectedReason = "protected app";

// Fixed allowlist (issue #243): title IDs outside PPSA and CUSA that the filter may hide. The list is a
// constant, not a switch: the Orbit Store, the media gallery and the PlayStation Store. The write and the
// catalog accept them only when EDEN_VISIBILITY_ALLOWLIST is on, read once at start. The protected list
// still wins over this list.
inline constexpr std::string_view kAllowlistedTitles[] = {"ORBT00001", "NPXS40075", "NPXS40047"};
inline constexpr const char* kAllowlistSwitch = "EDEN_VISIBILITY_ALLOWLIST";

inline bool IsAllowlisted(std::string_view title_id) {
    for (std::string_view id : kAllowlistedTitles)
        if (id == title_id) return true;
    return false;
}

enum class Action { visible, hidden, untouched };

struct PlanRow {
    std::string title_id;
    Action action = Action::untouched;
    std::string reason;
};

struct UserPlan {
    std::string user_id;
    bool baseline = false; // a console user missing from the matrix: the unfiltered baseline
    std::vector<PlanRow> rows;
};

// One plan per managed user (every matrix user) and per unknown console user. An unknown user gets
// the unfiltered baseline, which hides nothing. With protected_follow on, a mapped protected app follows
// the matrix (issue #255).
inline std::vector<UserPlan> Plan(const Mapping& mapping, const VisibilityMatrix::Matrix& matrix,
                                  const std::vector<std::string>& console_users,
                                  bool protected_follow = false);

namespace detail {

// Normalises a path into "a/b/c". Returns false on a ".." segment or an empty path.
inline bool NormalizeSegments(std::string_view path, std::string& out) {
    out.clear();
    std::size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        const std::size_t start = i;
        while (i < path.size() && path[i] != '/') ++i;
        const std::string_view segment = path.substr(start, i - start);
        if (segment.empty() || segment == ".") continue;
        if (segment == "..") return false;
        if (!out.empty()) out += '/';
        out += segment;
    }
    return !out.empty();
}

inline bool DigitsAfterPrefix(std::string_view id) {
    if (id.size() != 9) return false;
    for (char c : id.substr(4))
        if (c < '0' || c > '9') return false;
    return true;
}

inline bool ValidTitleId(std::string_view id) {
    return id.substr(0, 4) == "PPSA" && DigitsAfterPrefix(id);
}

inline bool ValidNativeTitleId(std::string_view id) {
    return (id.substr(0, 4) == "PPSA" || id.substr(0, 4) == "CUSA") && DigitsAfterPrefix(id);
}

// A tile link title ID: four uppercase letters and five digits.
inline bool ValidTileLinkTitleId(std::string_view id) {
    if (id.size() != 9) return false;
    for (char c : id.substr(0, 4))
        if (c < 'A' || c > 'Z') return false;
    return DigitsAfterPrefix(id);
}

// The tile links split into the valid ones (one key, one title ID) and the ambiguous keys and title
// IDs. A native line of another game on a linked title ID also names it.
struct LinkIndex {
    std::map<std::string, std::string> title_of_key;
    std::map<std::string, std::string> key_of_title;
    std::map<std::string, bool> ambiguous_keys;
    std::map<std::string, bool> ambiguous_titles;
};

inline LinkIndex IndexLinks(const std::vector<TileLink>& links,
                            const std::vector<NativeGame>& natives) {
    std::map<std::string, int> key_uses;
    std::map<std::string, int> title_uses;
    for (const TileLink& link : links) {
        ++key_uses[link.game_key];
        ++title_uses[link.title_id];
    }
    for (const NativeGame& native : natives)
        if (key_uses.count(native.game_key) == 0) ++title_uses[native.title_id];
    LinkIndex index;
    for (const TileLink& link : links) {
        if (key_uses[link.game_key] == 1 && title_uses[link.title_id] == 1) {
            index.title_of_key[link.game_key] = link.title_id;
            index.key_of_title[link.title_id] = link.game_key;
        } else {
            index.ambiguous_keys[link.game_key] = true;
            index.ambiguous_titles[link.title_id] = true;
        }
    }
    return index;
}

inline bool ProtectedTitle(std::string_view title_id) {
    for (const ProtectedApp& app : kProtectedApps)
        if (app.title_id == title_id) return true;
    return false;
}

inline PlanRow ManagedRow(const TileRow& tile, const VisibilityMatrix::Matrix& matrix,
                          std::string_view user_id, bool protected_follow) {
    if (tile.protected_app && !(protected_follow && tile.status == Status::mapped))
        return {tile.title_id, Action::visible, kProtectedReason};
    switch (tile.status) {
    case Status::unknown: return {tile.title_id, Action::untouched, "unknown tile"};
    case Status::ambiguous: return {tile.title_id, Action::untouched, "ambiguous tile"};
    case Status::reused: return {tile.title_id, Action::untouched, "reused title ID"};
    case Status::mapped: break;
    }
    const std::optional<bool> cell = VisibilityMatrix::Visible(matrix, tile.game_key, user_id);
    if (!cell) return {tile.title_id, Action::untouched, "game not in matrix"};
    return *cell ? PlanRow{tile.title_id, Action::visible, "user sees game"}
                 : PlanRow{tile.title_id, Action::hidden, "user does not see game"};
}

} // namespace detail

inline std::string RomIdentity(std::string_view rom, const std::vector<StorageRoot>& roots) {
    if (rom.empty()) return {};
    std::string relative;
    if (rom.front() != '/') {
        for (const StorageRoot& root : roots) {
            if (root.alias != kGameFilesAlias) continue;
            if (!detail::NormalizeSegments(rom, relative)) return {};
            return std::string{kGameFilesAlias} + ":" + relative;
        }
        return {};
    }
    const StorageRoot* best = nullptr;
    for (const StorageRoot& root : roots) {
        const std::string_view base = root.path;
        if (base.empty() || !rom.starts_with(base)) continue;
        if (rom.size() == base.size() || rom[base.size()] != '/') continue;
        if (best == nullptr || base.size() > best->path.size()) best = &root;
    }
    if (best == nullptr) return {};
    if (!detail::NormalizeSegments(rom.substr(best->path.size()), relative)) return {};
    return best->alias + ":" + relative;
}

inline bool IsProtected(std::string_view title_id) {
    return detail::ProtectedTitle(title_id);
}

inline Mapping Resolve(const std::vector<TileRecord>& tiles, const std::vector<CatalogGame>& games,
                       const std::vector<StorageRoot>& roots,
                       const std::vector<NativeGame>& all_natives,
                       const std::vector<TileLink>& links) {
    const detail::LinkIndex link_index = detail::IndexLinks(links, all_natives);
    const auto linked_key = [&](const std::string& key) {
        return link_index.title_of_key.count(key) != 0 || link_index.ambiguous_keys.count(key) != 0;
    };
    const auto linked_title = [&](const std::string& title) {
        return link_index.key_of_title.count(title) != 0 ||
               link_index.ambiguous_titles.count(title) != 0;
    };
    // A tile link wins over a native line of the same game.
    std::vector<NativeGame> natives;
    for (const NativeGame& native : all_natives)
        if (!linked_key(native.game_key)) natives.push_back(native);

    std::map<std::string, int> title_uses;
    for (const TileRecord& tile : tiles) ++title_uses[tile.title_id];
    for (const NativeGame& native : natives) ++title_uses[native.title_id];

    std::vector<std::string> tile_identity(tiles.size());
    std::vector<bool> tile_valid(tiles.size(), false);
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const TileRecord& tile = tiles[i];
        tile_identity[i] = RomIdentity(tile.rom, roots);
        tile_valid[i] = title_uses[tile.title_id] == 1 && detail::ValidTitleId(tile.title_id) &&
                        tile.target == kEmulatorTarget && !tile.system_or_core.empty() &&
                        !tile_identity[i].empty() && !linked_title(tile.title_id);
    }

    std::vector<std::string> game_identity(games.size());
    std::vector<bool> game_valid(games.size(), false);
    for (std::size_t j = 0; j < games.size(); ++j) {
        game_identity[j] = RomIdentity(games[j].rom, roots);
        game_valid[j] = !games[j].game_key.empty() && !games[j].system_or_core.empty() &&
                        !game_identity[j].empty() && !linked_key(games[j].game_key);
    }

    std::vector<std::vector<std::size_t>> tile_games(tiles.size());
    std::vector<std::vector<std::size_t>> game_tiles(games.size());
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        if (!tile_valid[i]) continue;
        for (std::size_t j = 0; j < games.size(); ++j) {
            if (!game_valid[j]) continue;
            if (tile_identity[i] != game_identity[j] ||
                tiles[i].system_or_core != games[j].system_or_core)
                continue;
            tile_games[i].push_back(j);
            game_tiles[j].push_back(i);
        }
    }

    Mapping mapping;
    std::vector<bool> game_native(games.size(), false);
    std::vector<bool> game_link_native(games.size(), false);
    for (std::size_t j = 0; j < games.size(); ++j) {
        const std::string& key = games[j].game_key;
        if (linked_key(key)) {
            GameRow row{key, Status::ambiguous, {}};
            const auto link = link_index.title_of_key.find(key);
            if (link != link_index.title_of_key.end() && title_uses[link->second] <= 1) {
                row.status = Status::mapped;
                row.title_id = link->second;
                game_link_native[j] = title_uses[link->second] == 0;
            }
            mapping.games.push_back(std::move(row));
            continue;
        }
        const NativeGame* native = nullptr;
        int candidates = 0;
        for (const NativeGame& entry : natives) {
            if (entry.game_key != key) continue;
            native = &entry;
            ++candidates;
        }
        GameRow row{key, Status::unknown, {}};
        if (candidates > 1) {
            game_native[j] = true;
            row.status = Status::ambiguous;
        } else if (candidates == 1) {
            game_native[j] = true;
            // An allowlisted ID reaches the natives only through a catalog parsed with the switch on.
            if (!detail::ValidNativeTitleId(native->title_id) && !IsAllowlisted(native->title_id)) {
                row.status = Status::unknown;
            } else if (title_uses[native->title_id] > 1) {
                row.status = Status::reused;
            } else if (linked_title(native->title_id)) {
                row.status = Status::ambiguous;
            } else if (game_valid[j] && !game_tiles[j].empty()) {
                row.status = Status::ambiguous;
            } else {
                row.status = Status::mapped;
                row.title_id = native->title_id;
            }
        } else if (game_valid[j] && !game_tiles[j].empty()) {
            const std::size_t i = game_tiles[j].front();
            row.status = game_tiles[j].size() == 1 && tile_games[i].size() == 1 ? Status::mapped
                                                                                : Status::ambiguous;
            if (row.status == Status::mapped) row.title_id = tiles[i].title_id;
        }
        mapping.games.push_back(std::move(row));
    }
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        TileRow row{tiles[i].title_id, Status::unknown, {}, false, false};
        const auto link = link_index.key_of_title.find(tiles[i].title_id);
        if (title_uses[tiles[i].title_id] > 1) {
            row.status = Status::reused;
        } else if (link != link_index.key_of_title.end()) {
            row.status = Status::mapped;
            row.game_key = link->second;
        } else if (link_index.ambiguous_titles.count(tiles[i].title_id) != 0) {
            row.status = Status::ambiguous;
        } else if (tile_valid[i] && !tile_games[i].empty()) {
            const std::size_t j = tile_games[i].front();
            row.status = tile_games[i].size() == 1 && game_tiles[j].size() == 1 && !game_native[j]
                             ? Status::mapped
                             : Status::ambiguous;
            if (row.status == Status::mapped) row.game_key = games[j].game_key;
        }
        mapping.tiles.push_back(std::move(row));
    }
    for (std::size_t j = 0; j < games.size(); ++j) {
        if (!(game_native[j] || game_link_native[j]) || mapping.games[j].status != Status::mapped)
            continue;
        mapping.tiles.push_back(
            {mapping.games[j].title_id, Status::mapped, games[j].game_key, false, true});
    }

    for (const ProtectedApp& app : kProtectedApps) {
        bool listed = false;
        for (TileRow& row : mapping.tiles) {
            if (row.title_id != app.title_id) continue;
            row.protected_app = true;
            listed = true;
        }
        if (!listed) mapping.tiles.push_back({std::string{app.title_id}, Status::unknown, {}, true});
    }
    return mapping;
}

inline std::vector<UserPlan> Plan(const Mapping& mapping, const VisibilityMatrix::Matrix& matrix,
                                  const std::vector<std::string>& console_users, bool protected_follow) {
    std::vector<UserPlan> plans;
    for (const VisibilityMatrix::User& user : matrix.users) {
        UserPlan plan{user.id, false, {}};
        for (const TileRow& tile : mapping.tiles)
            plan.rows.push_back(detail::ManagedRow(tile, matrix, user.id, protected_follow));
        plans.push_back(std::move(plan));
    }
    for (const std::string& console_user : console_users) {
        const std::string user_id = VisibilityMatrix::CanonicalUserId(console_user);
        bool managed = false;
        for (const VisibilityMatrix::User& user : matrix.users)
            if (user.id == user_id) managed = true;
        bool planned = false;
        for (const UserPlan& plan : plans)
            if (plan.user_id == user_id) planned = true;
        if (managed || planned) continue;
        UserPlan plan{user_id, true, {}};
        for (const TileRow& tile : mapping.tiles)
            plan.rows.push_back({tile.title_id, Action::visible, "baseline"});
        plans.push_back(std::move(plan));
    }
    return plans;
}

// Issue #256: for each user ID of EDEN_VISIBILITY_UNLISTED_HIDDEN (read once at start, default unset), the
// plan hides every game tile of the user's table that no sheet row maps. It replaces the allowlist of the
// foreign visd daemon.
inline constexpr const char* kUnlistedSwitch = "EDEN_VISIBILITY_UNLISTED_HIDDEN";
inline constexpr const char* kUnlistedReason = "unlisted";

// The title IDs of each listed user's table, keyed by the canonical user ID.
using UnlistedTitles = std::map<std::string, std::vector<std::string>>;

// A comma-separated list of console user IDs of 9 or 10 digits, padded as in #245. Unset or empty lists
// no user. Any other entry rejects the whole value, and users is then empty.
inline bool ParseUnlistedUsers(const char* value, std::vector<std::string>& users) {
    users.clear();
    if (value == nullptr || value[0] == '\0') return true;
    std::vector<std::string> parsed;
    std::string_view rest{value};
    for (;;) {
        const std::size_t comma = rest.find(',');
        std::string_view entry = rest.substr(0, comma);
        while (!entry.empty() && entry.front() == ' ') entry.remove_prefix(1);
        while (!entry.empty() && entry.back() == ' ') entry.remove_suffix(1);
        if (entry.size() != 9 && entry.size() != 10) return false;
        for (char c : entry)
            if (c < '0' || c > '9') return false;
        parsed.push_back(VisibilityMatrix::CanonicalUserId(entry));
        if (comma == std::string_view::npos) break;
        rest = rest.substr(comma + 1);
    }
    users = std::move(parsed);
    return true;
}

// For each managed plan with an entry in titles: a PPSA or CUSA title that no sheet row maps is hidden
// with the reason "unlisted". A mapped, ambiguous or reused tile keeps its row. System titles, allowlisted
// titles, protected apps and a title with more than one row in the table stay out. A baseline plan and a
// user without an entry keep today's plan.
inline void HideUnlisted(std::vector<UserPlan>& plans, const Mapping& mapping, const UnlistedTitles& titles) {
    for (UserPlan& plan : plans) {
        if (plan.baseline) continue;
        const auto listed = titles.find(plan.user_id);
        if (listed == titles.end()) continue;
        std::map<std::string, int> uses;
        for (const std::string& title : listed->second) ++uses[title];
        for (const auto& [title, count] : uses) {
            if (count != 1 || !detail::ValidNativeTitleId(title) || IsProtected(title) || IsAllowlisted(title))
                continue;
            const TileRow* tile = nullptr;
            for (const TileRow& row : mapping.tiles)
                if (row.title_id == title) tile = &row;
            if (tile != nullptr && (tile->status != Status::unknown || tile->protected_app)) continue;
            PlanRow* existing = nullptr;
            for (PlanRow& row : plan.rows)
                if (row.title_id == title) existing = &row;
            if (existing != nullptr)
                *existing = {title, Action::hidden, kUnlistedReason};
            else
                plan.rows.push_back({title, Action::hidden, kUnlistedReason});
        }
    }
}

} // namespace Eden::VisibilityPlan
