// SPDX-License-Identifier: GPL-3.0-or-later
// Resident tile filter payload entry point (spec #195, issue #203).
#include "../env_file.h"
#include "../visibility_scan.h"
#include "inspect.h"
#include "switch.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// Applies the same env.txt places the app reads, in the same order, so the owner can set the
// tile filter switches where the other switches live. Each switch below is read once, after this.
void ApplyEnvFiles()
{
    for (const char* path : {"/data/eglantineps5/config/env.txt",
                             "/data/homebrew/PPSA98515/env.txt", "/data/eglantineps5/env.txt"}) {
        std::vector<Eden::EnvFile::Entry> entries;
        if (!Eden::EnvFile::Read(path, entries))
            continue;
        for (const Eden::EnvFile::Entry& entry : entries)
            setenv(entry.name.c_str(), entry.value.c_str(), 1);
    }
}

} // namespace

int main()
{
    ApplyEnvFiles();
    // Read once at start. Unset, empty or 0 is off, which is the default.
    const char* const mode = std::getenv("EDEN_TILE_FILTER");
    if (mode == nullptr || mode[0] == '\0' || std::strcmp(mode, "0") == 0) {
        std::fprintf(stderr,
                     "tile-filter: off (EDEN_TILE_FILTER is unset or 0; set EDEN_TILE_FILTER=inspect)\n");
        return 0;
    }
    if (std::strcmp(mode, Eden::TileFilter::kInspectMode) != 0) {
        std::fprintf(stderr, "tile-filter: unsupported EDEN_TILE_FILTER mode: %s\n", mode);
        return 2;
    }
    const char* const database = std::getenv(Eden::TileFilter::kDatabaseSwitch);
    const char* const output = std::getenv(Eden::TileFilter::kOutputSwitch);
    Eden::TileFilter::InspectOptions options;
    options.database_path = (database != nullptr && database[0] != '\0')
                                ? database
                                : Eden::TileFilter::kDefaultDatabase;
    options.output_dir = (output != nullptr && output[0] != '\0')
                             ? output
                             : Eden::TileFilter::kDefaultOutputDir;
    const char* const catalog = std::getenv(Eden::TileFilter::kCatalogSwitch);
    const char* const cache = std::getenv(Eden::TileFilter::kCacheSwitch);
    options.visibility_plan =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityPlan::kSwitch));
    options.visibility_native =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kNativeSwitch));
    options.visibility_catalog = catalog != nullptr ? catalog : "";
    options.visibility_cache = cache != nullptr ? cache : "";
    const Eden::TileFilter::InspectResult result = Eden::TileFilter::Inspect(options);
    if (!result.ok) {
        std::fprintf(stderr, "tile-filter: inspect failed: %s\n", result.error.c_str());
        return 1;
    }
    std::printf("TILE_FILTER inspect result=ok snapshot=%s log=%s\n",
                result.snapshot_path.c_str(), result.log_path.c_str());
    return 0;
}
