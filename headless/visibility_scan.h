// SPDX-License-Identifier: GPL-3.0-or-later
// The text side of the visibility plan (spec #195, issue #207): the switch, the local catalog, the
// forwarder metadata read from forwarder.json and param.json, and the report lines that inspect
// prints. These functions take text and return values; the inspect mode does the file reads.
#pragma once
#include "visibility_matrix.h"
#include "visibility_plan.h"

#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityScan {

// The plan runs only when EDEN_VISIBILITY_PLAN is set and not 0. The inspect mode reads it once.
inline bool SwitchEnabled(const char* value) {
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

// The local catalog, owned by the console: storage roots with their stable aliases, the console
// users to plan for, and the ROM and system of each game of the matrix.
struct Catalog {
    std::vector<VisibilityPlan::StorageRoot> roots;
    std::vector<std::string> users;
    std::vector<VisibilityPlan::CatalogGame> games;
    std::vector<VisibilityPlan::NativeGame> natives;
    std::vector<VisibilityPlan::TileLink> tiles;
};

namespace detail {

inline std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return text;
}

// The value of the first JSON string after token. Escaped quotes and backslashes are unescaped.
inline std::string StringAfter(std::string_view text, std::string_view token) {
    const std::size_t at = text.find(token);
    if (at == std::string_view::npos) return {};
    std::size_t i = text.find('"', at + token.size());
    if (i == std::string_view::npos) return {};
    std::string value;
    for (++i; i < text.size() && text[i] != '"'; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) ++i;
        value += text[i];
    }
    return value;
}

// The title ID in a param.json contentId "UP9000-<title ID>_00-...".
inline std::string TitleIdFromParam(std::string_view param) {
    const std::string_view prefix = "UP9000-";
    const std::size_t at = param.find(prefix);
    if (at == std::string_view::npos) return {};
    std::string id;
    for (std::size_t i = at + prefix.size(); i < param.size() && param[i] != '_' && param[i] != '"'; ++i)
        id += param[i];
    return id;
}

inline std::string_view Dash(std::string_view value) {
    return value.empty() ? std::string_view{"-"} : value;
}

inline const char* ActionName(VisibilityPlan::Action action) {
    switch (action) {
    case VisibilityPlan::Action::visible: return "visible";
    case VisibilityPlan::Action::hidden: return "hidden";
    case VisibilityPlan::Action::untouched: return "untouched";
    }
    return "untouched";
}

inline const char* StatusName(VisibilityPlan::Status status) {
    switch (status) {
    case VisibilityPlan::Status::mapped: return "mapped";
    case VisibilityPlan::Status::unknown: return "unknown";
    case VisibilityPlan::Status::ambiguous: return "ambiguous";
    case VisibilityPlan::Status::reused: return "reused";
    }
    return "unknown";
}

// A "tile <key> <title ID>" catalog line (issue #246), the fifth directive of ParseCatalog. The title ID has four uppercase letters and five
// digits. Returns false on a malformed line.
inline bool ParseTileLine(std::string_view rest, Catalog& out) {
    const std::size_t second = rest.find(' ');
    if (second == std::string_view::npos) return false;
    const std::string_view key = Trim(rest.substr(0, second));
    const std::string_view title = Trim(rest.substr(second + 1));
    if (key.empty() || !VisibilityPlan::detail::ValidTileLinkTitleId(title)) return false;
    out.tiles.push_back({std::string{key}, std::string{title}});
    return true;
}

} // namespace detail

// One directive per line: "root <alias> <path>", "user <id>", "game <key> <system> <ROM path>" or
// "native <key> <title ID>". A user ID goes through VisibilityMatrix::CanonicalUserId.
// Blank lines and lines starting with # are ignored. Any other line rejects the catalog.
// A native title ID is PPSA or CUSA; with allowlist on (EDEN_VISIBILITY_ALLOWLIST,
// issue #243) it may also be an ID of VisibilityPlan::kAllowlistedTitles.
inline bool ParseCatalog(std::string_view text, Catalog& out, bool allowlist = false) {
    out = Catalog{};
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        std::string_view line = detail::Trim(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (line.empty() || line.front() == '#') continue;

        const std::size_t first = line.find(' ');
        if (first == std::string_view::npos) return false;
        const std::string_view verb = line.substr(0, first);
        const std::string_view rest = detail::Trim(line.substr(first + 1));

        if (verb == "root") {
            const std::size_t second = rest.find(' ');
            if (second == std::string_view::npos) return false;
            std::string_view path = detail::Trim(rest.substr(second + 1));
            while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
            const std::string_view alias = detail::Trim(rest.substr(0, second));
            if (alias.empty() || path.empty()) return false;
            out.roots.push_back({std::string{alias}, std::string{path}});
        } else if (verb == "user") {
            if (rest.empty()) return false;
            out.users.push_back(VisibilityMatrix::CanonicalUserId(rest));
        } else if (verb == "game") {
            const std::size_t second = rest.find(' ');
            if (second == std::string_view::npos) return false;
            const std::string_view after_key = detail::Trim(rest.substr(second + 1));
            const std::size_t third = after_key.find(' ');
            if (third == std::string_view::npos) return false;
            const std::string_view rom = detail::Trim(after_key.substr(third + 1));
            const std::string_view key = detail::Trim(rest.substr(0, second));
            const std::string_view system = detail::Trim(after_key.substr(0, third));
            if (key.empty() || system.empty() || rom.empty()) return false;
            out.games.push_back({std::string{key}, std::string{system}, std::string{rom}});
        } else if (verb == "native") {
            const std::size_t second = rest.find(' ');
            if (second == std::string_view::npos) return false;
            const std::string_view key = detail::Trim(rest.substr(0, second));
            const std::string_view title = detail::Trim(rest.substr(second + 1));
            const bool listed = allowlist && VisibilityPlan::IsAllowlisted(title);
            if (key.empty() || (!VisibilityPlan::detail::ValidNativeTitleId(title) && !listed))
                return false;
            out.natives.push_back({std::string{key}, std::string{title}});
        } else if (verb == "tile") {
            if (!detail::ParseTileLine(rest, out)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// The tile of one forwarder folder: the title ID from param.json, and the target, the --rom
// argument and the system or core from forwarder.json. A missing field stays empty and the
// resolver rejects the tile.
inline VisibilityPlan::TileRecord ParseForwarder(std::string_view forwarder_json,
                                                 std::string_view param_json) {
    VisibilityPlan::TileRecord tile;
    tile.title_id = detail::TitleIdFromParam(param_json);
    tile.target = detail::StringAfter(forwarder_json, "\"target\"");
    tile.rom = detail::StringAfter(forwarder_json, "\"--rom\"");
    tile.system_or_core = detail::StringAfter(forwarder_json, "\"system_or_core\"");
    return tile;
}

// The lines that inspect prints for the plan. Lines hold no ROM path: only game keys, title IDs,
// user IDs and the planned action of each tile. The unlisted titles (issue #256) hide, for each listed
// user, the game tiles that no sheet row maps; their rows carry the reason "unlisted".
inline std::vector<std::string> Report(const VisibilityPlan::Mapping& mapping,
                                       const Eden::VisibilityMatrix::Matrix& matrix,
                                       const std::vector<std::string>& console_users,
                                       const VisibilityPlan::UnlistedTitles& unlisted = {}) {
    std::vector<std::string> lines;
    for (const VisibilityPlan::GameRow& game : mapping.games)
        lines.push_back("TILE_FILTER plan game=" + game.game_key +
                        " status=" + detail::StatusName(game.status) +
                        " title=" + std::string{detail::Dash(game.title_id)});
    for (const VisibilityPlan::TileRow& tile : mapping.tiles)
        lines.push_back("TILE_FILTER plan tile=" + tile.title_id +
                        " status=" + detail::StatusName(tile.status) +
                        " game=" + std::string{detail::Dash(tile.game_key)} +
                        " protected=" + (tile.protected_app ? "yes" : "no"));
    std::vector<VisibilityPlan::UserPlan> plans = VisibilityPlan::Plan(mapping, matrix, console_users);
    VisibilityPlan::HideUnlisted(plans, mapping, unlisted);
    for (const VisibilityPlan::UserPlan& plan : plans) {
        lines.push_back("TILE_FILTER plan user=" + plan.user_id +
                        " baseline=" + (plan.baseline ? "yes" : "no"));
        std::size_t hidden = 0;
        std::size_t visible = 0;
        std::size_t untouched = 0;
        for (const VisibilityPlan::PlanRow& row : plan.rows) {
            lines.push_back("TILE_FILTER plan user=" + plan.user_id + " tile=" + row.title_id +
                            " action=" + detail::ActionName(row.action) + " reason=" + row.reason);
            if (row.action == VisibilityPlan::Action::hidden) ++hidden;
            else if (row.action == VisibilityPlan::Action::visible) ++visible;
            else ++untouched;
        }
        // The plan rows follow the tile order, so row i belongs to tile i.
        for (std::size_t i = 0; i < mapping.tiles.size() && i < plan.rows.size(); ++i) {
            const VisibilityPlan::TileRow& tile = mapping.tiles[i];
            if (!tile.native) continue;
            lines.push_back("TILE_FILTER plan user=" + plan.user_id + " native game=" + tile.game_key +
                            " title=" + tile.title_id +
                            " action=" + detail::ActionName(plan.rows[i].action) +
                            " reason=" + plan.rows[i].reason);
        }
        lines.push_back("TILE_FILTER plan user=" + plan.user_id + " changes hidden=" +
                        std::to_string(hidden) + " visible=" + std::to_string(visible) +
                        " untouched=" + std::to_string(untouched));
    }
    return lines;
}

} // namespace Eden::VisibilityScan
