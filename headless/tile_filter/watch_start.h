// SPDX-License-Identifier: GPL-3.0-or-later
// The checks that run before a sync or watch step fetches (issue #298). A refused start names its reason,
// and the autoload watch start logs that reason to autoload.log before it returns.
#pragma once

#include "plan_inputs.h"
#include "sheet_elf.h"
#include "sheet_policy.h"
#include "switch.h"
#include "../visibility_plan.h"
#include "../visibility_scan.h"

#include <string>
#include <vector>

namespace Eden::TileFilter {

// The copies the console autoloader runs from, one per USB port the console may mount, then the app folder copy.
inline std::vector<std::string> InstalledElfCandidates() {
    std::vector<std::string> candidates;
    for (int port = 0; port <= 7; ++port)
        candidates.push_back("/mnt/usb" + std::to_string(port) + "/ps5_autoloader/tile-filter.elf");
    candidates.push_back("/data/homebrew/PPSA98515/tile-filter.elf");
    return candidates;
}

// The autoloader may pass argv[0] as a bare name that does not open from the working directory. The
// installed copies go first, so the hash comes from a path that opens at boot, and argv[0] is the fallback.
inline bool HashRunningElf(const std::string& argv0, const std::vector<std::string>& installed,
                           std::string& sha256) {
    for (const std::string& path : installed)
        if (ElfHashFile(path.c_str(), sha256))
            return true;
    return ElfHashFile(argv0.c_str(), sha256);
}

struct WatchStartInputs {
    std::string argv0;
    std::vector<std::string> installed_elfs;
    const char* fetch_switch = nullptr;    // EDEN_TILE_FILTER_FETCH
    const char* endpoint_switch = nullptr; // EDEN_TILE_FILTER_SHEET_ENDPOINT
    const char* unlisted_switch = nullptr; // EDEN_VISIBILITY_UNLISTED_HIDDEN
    bool native = false;                   // EDEN_VISIBILITY_NATIVE
    bool ownership = false;                // EDEN_VISIBILITY_OWNERSHIP
    const char* cache_switch = nullptr;    // EDEN_VISIBILITY_CSV
    const char* catalog_switch = nullptr;  // EDEN_VISIBILITY_CATALOG
};

struct WatchStart {
    const char* refusal = nullptr; // the reason name of a refused start; nullptr when the start passes
    int exit_code = 0;             // the exit code of a refused start
    bool fetch_off = false;        // EDEN_TILE_FILTER_FETCH is off: the step does nothing and exits 0
    std::string elf_sha256;
    SheetEndpoint endpoint = SheetEndpoint::Export;
    std::vector<std::string> unlisted_users;
    VisibilityScan::Catalog catalog;
};

inline void Refuse(WatchStart& start, const char* reason, int exit_code) {
    start.refusal = reason;
    start.exit_code = exit_code;
}

// The order of the checks and their exit codes are those of the sync and watch steps: the hash and the
// endpoint come first, the fetch switch comes next, and the unlisted users, the cache and the catalog last.
inline WatchStart CheckWatchStart(const WatchStartInputs& in) {
    WatchStart start;
    if (!HashRunningElf(in.argv0, in.installed_elfs, start.elf_sha256)) {
        Refuse(start, "elf_unhashable", 1);
        return start;
    }
    if (!ParseSheetEndpoint(in.endpoint_switch, start.endpoint)) {
        Refuse(start, "endpoint_invalid", 2);
        return start;
    }
    if (!ReadSheetConfig(in.fetch_switch).fetch_enabled) {
        start.fetch_off = true;
        return start;
    }
    if (!VisibilityPlan::ParseUnlistedUsers(in.unlisted_switch, start.unlisted_users)) {
        Refuse(start, "unlisted_invalid", 1);
        return start;
    }
    if (!start.unlisted_users.empty() && (!in.native || !in.ownership)) {
        Refuse(start, "unlisted_needs_native_ownership", 1);
        return start;
    }
    if (in.cache_switch == nullptr || in.cache_switch[0] == '\0') {
        Refuse(start, "cache_unset", 1);
        return start;
    }
    if (!LoadCatalog(in.catalog_switch, start.catalog)) {
        Refuse(start, "catalog_unreadable", 1);
        return start;
    }
    return start;
}

} // namespace Eden::TileFilter
