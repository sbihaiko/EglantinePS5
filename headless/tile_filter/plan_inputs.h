// SPDX-License-Identifier: GPL-3.0-or-later
// The plan inputs of the tile filter: the forwarder folders on the console and the mapping of the
// matrix games to them. The inspect mode and the apply-once command both read them (spec #195,
// issues #207 and #239).
#pragma once
#include "tile_files.h"
#include "../visibility_matrix.h"
#include "../visibility_plan.h"
#include "../visibility_scan.h"

#include <dirent.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace Eden::TileFilter {

// Reads each forwarder folder's forwarder.json and param.json. The folder name only locates the
// files; the tile identity comes from the metadata.
inline std::vector<VisibilityPlan::TileRecord> ScanForwarders(const std::string& root) {
    std::vector<VisibilityPlan::TileRecord> tiles;
    DIR* dir = opendir(root.c_str());
    if (dir == nullptr)
        return tiles;
    while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        std::string forwarder;
        std::string param;
        if (!ReadText(root + "/" + name + "/forwarder.json", forwarder))
            continue;
        ReadText(root + "/" + name + "/sce_sys/param.json", param);
        tiles.push_back(VisibilityScan::ParseForwarder(forwarder, param));
    }
    closedir(dir);
    std::sort(tiles.begin(), tiles.end(), [](const VisibilityPlan::TileRecord& a,
                                             const VisibilityPlan::TileRecord& b) {
        return a.title_id != b.title_id ? a.title_id < b.title_id : a.rom < b.rom;
    });
    return tiles;
}

// Reads and parses the catalog at path for apply-once, autoload, sync and watch (issue #248). The
// EDEN_VISIBILITY_ALLOWLIST switch is passed to ParseCatalog, as inspect does. False when the path is
// unset, unreadable or the catalog is rejected.
inline bool LoadCatalog(const char* path, VisibilityScan::Catalog& out) {
    std::string text;
    return path != nullptr && ReadText(path, text) &&
           VisibilityScan::ParseCatalog(
               text, out, VisibilityScan::SwitchEnabled(std::getenv(VisibilityPlan::kAllowlistSwitch)));
}

// Maps each game of the matrix to a forwarder tile. The catalog gives each game its ROM. Native
// games join the mapping only when natives is set. A catalog tile line always maps its game to a
// forwarder tile; a tile line that names no forwarder folder joins only when natives is set.
inline VisibilityPlan::Mapping MapMatrix(const VisibilityScan::Catalog& catalog,
                                         const VisibilityMatrix::Matrix& matrix, bool natives,
                                         const std::string& forwarder_root) {
    std::vector<VisibilityPlan::CatalogGame> games;
    for (const VisibilityMatrix::Game& row : matrix.games) {
        VisibilityPlan::CatalogGame game{row.game_key, row.system_or_core, {}};
        for (const VisibilityPlan::CatalogGame& known : catalog.games)
            if (known.game_key == row.game_key && known.system_or_core == row.system_or_core)
                game.rom = known.rom;
        games.push_back(std::move(game));
    }
    const std::vector<VisibilityPlan::NativeGame> native_games =
        natives ? catalog.natives : std::vector<VisibilityPlan::NativeGame>{};
    const std::vector<VisibilityPlan::TileRecord> tiles = ScanForwarders(forwarder_root);
    std::vector<VisibilityPlan::TileLink> links;
    for (const VisibilityPlan::TileLink& link : catalog.tiles) {
        bool forwarder = false;
        for (const VisibilityPlan::TileRecord& tile : tiles)
            if (tile.title_id == link.title_id) forwarder = true;
        if (forwarder || natives) links.push_back(link);
    }
    return VisibilityPlan::Resolve(tiles, games, catalog.roots, native_games, links);
}

} // namespace Eden::TileFilter
