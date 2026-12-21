// SPDX-License-Identifier: GPL-3.0-or-later
// Resident tile filter payload entry point (spec #195, issue #203).
#include "../env_file.h"
#include "../visibility_scan.h"
#include "../visibility_measure.h"
#include "../visibility_write.h"
#include "inspect.h"
#include "sheet_elf.h"
#include "sheet_ps5.h"
#include "single_write.h"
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

Eden::TileFilter::SingleWriteOptions WriteOptionsFromEnv()
{
    const char* const database = std::getenv(Eden::TileFilter::kDatabaseSwitch);
    const char* const output = std::getenv(Eden::TileFilter::kOutputSwitch);
    const char* const suffix = std::getenv(Eden::VisibilityWrite::kUserSwitch);
    const char* const title = std::getenv(Eden::VisibilityWrite::kTitleSwitch);
    Eden::TileFilter::SingleWriteOptions options;
    options.database_path = (database != nullptr && database[0] != '\0')
                                ? database
                                : Eden::TileFilter::kDefaultDatabase;
    options.output_dir = (output != nullptr && output[0] != '\0')
                             ? output
                             : Eden::TileFilter::kDefaultOutputDir;
    options.suffix = suffix != nullptr ? suffix : "";
    options.title_id = title != nullptr ? title : "";
    return options;
}

int RunWriteMode()
{
    if (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityWrite::kSwitch))) {
        std::fprintf(stderr, "tile-filter: visibility write is off (set %s=1 to write)\n",
                     Eden::VisibilityWrite::kSwitch);
        return 0;
    }
    return Eden::TileFilter::RunSingleTileWrite(WriteOptionsFromEnv());
}

int RunMeasureMode()
{
    if (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityMeasure::kSwitch)) ||
        !Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityWrite::kSwitch))) {
        std::fprintf(stderr, "tile-filter: visibility measure is off (set %s=1 and %s=1)\n",
                     Eden::VisibilityMeasure::kSwitch, Eden::VisibilityWrite::kSwitch);
        return 0;
    }
    const char* const case_label = std::getenv(Eden::VisibilityMeasure::kCaseSwitch);
    const char* const delay = std::getenv(Eden::VisibilityMeasure::kDelaySwitch);
    return Eden::TileFilter::RunMeasure(
        WriteOptionsFromEnv(), case_label != nullptr ? case_label : "",
        delay != nullptr ? delay : "",
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityMeasure::kDetachSwitch)));
}

int RunFetchMode(const char* elf_path)
{
    std::string elf_sha256;
    if (!Eden::TileFilter::ElfHashFile(elf_path, elf_sha256)) {
        std::fprintf(stderr, "tile-filter: cannot hash the running ELF at %s\n", elf_path);
        return 1;
    }
    const char* const sheet_id = std::getenv(Eden::TileFilter::kSheetIdSwitch);
    const char* const gid = std::getenv(Eden::TileFilter::kGidSwitch);
    const Eden::TileFilter::SheetConfig config = Eden::TileFilter::SheetPs5Config(
        sheet_id != nullptr ? sheet_id : "", gid != nullptr ? gid : "", elf_sha256);
    Eden::TileFilter::SheetClient client(config, Eden::TileFilter::SheetPs5Runtime(config));
    const Eden::TileFilter::FetchOutcome outcome = client.Fetch();
    std::printf("TILE_FILTER fetch result=%s failure=%s\n", outcome.ok ? "ok" : "failed",
                Eden::TileFilter::FailureName(outcome.failure));
    return outcome.ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    ApplyEnvFiles();
    // Read once at start. Unset, empty or 0 is off, which is the default.
    const char* const mode = std::getenv("EDEN_TILE_FILTER");
    if (mode == nullptr || mode[0] == '\0' || std::strcmp(mode, "0") == 0) {
        std::fprintf(stderr,
                     "tile-filter: off (EDEN_TILE_FILTER is unset or 0; set EDEN_TILE_FILTER=inspect)\n");
        return 0;
    }
    if (std::strcmp(mode, Eden::TileFilter::kFetchMode) == 0) {
        return RunFetchMode(argc > 0 ? argv[0] : "");
    }
    if (std::strcmp(mode, Eden::TileFilter::kWriteMode) == 0) {
        return RunWriteMode();
    }
    if (std::strcmp(mode, Eden::TileFilter::kMeasureMode) == 0) {
        return RunMeasureMode();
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
