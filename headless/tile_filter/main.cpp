// SPDX-License-Identifier: GPL-3.0-or-later
// Resident tile filter payload entry point (spec #195, issue #203).
#include "../visibility_scan.h"
#include "../visibility_measure.h"
#include "../visibility_write.h"
#include "apply_once.h"
#include "autoload.h"
#include "env_files.h"
#include "inspect.h"
#include "plan_inputs.h"
#include "sheet_elf.h"
#include "sheet_ps5.h"
#include "single_write.h"
#include "switch.h"
#include "sync_once.h"
#include "watch_loop.h"
#include "watch_start.h"
#include "../visibility_poll.h"
#include <sys/stat.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <time.h>
#include <functional>
#include <string>
#include <vector>

namespace {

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
    options.allowlist =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityPlan::kAllowlistSwitch));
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

Eden::TileFilter::ApplyOptions ApplyOptionsFromEnv()
{
    const char* const database = std::getenv(Eden::TileFilter::kDatabaseSwitch);
    const char* const output = std::getenv(Eden::TileFilter::kOutputSwitch);
    const char* const cache = std::getenv(Eden::TileFilter::kCacheSwitch);
    const char* const matrix = std::getenv(Eden::TileFilter::kMatrixSwitch);
    Eden::TileFilter::ApplyOptions options;
    options.database_path = (database != nullptr && database[0] != '\0')
                                ? database
                                : Eden::TileFilter::kDefaultDatabase;
    options.output_dir = (output != nullptr && output[0] != '\0')
                             ? output
                             : Eden::TileFilter::kDefaultOutputDir;
    options.cache_path = cache != nullptr ? cache : "";
    options.matrix_path = matrix != nullptr ? matrix : "";
    options.ownership =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kOwnershipSwitch));
    options.protected_follow =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityPlan::kProtectedFollowSwitch));
    options.skip_row_count =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kSkipRowCountSwitch));
    return options;
}

// Reads EDEN_VISIBILITY_UNLISTED_HIDDEN once (issue #256). Unset or empty lists no user. A listed user
// needs EDEN_VISIBILITY_NATIVE, so that native sheet rows map, and EDEN_VISIBILITY_OWNERSHIP, so that a
// later sheet row can show a hidden tile again. Any other value refuses the run.
bool ReadUnlistedSwitch(const char* mode, std::vector<std::string>& users)
{
    if (!Eden::VisibilityPlan::ParseUnlistedUsers(
            std::getenv(Eden::VisibilityPlan::kUnlistedSwitch), users)) {
        std::fprintf(stderr, "tile-filter: %s refused: %s must list user IDs of 9 or 10 digits\n", mode,
                     Eden::VisibilityPlan::kUnlistedSwitch);
        return false;
    }
    if (!users.empty() &&
        (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kNativeSwitch)) ||
         !Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kOwnershipSwitch)))) {
        std::fprintf(stderr, "tile-filter: %s refused: %s needs %s=1 and %s=1\n", mode,
                     Eden::VisibilityPlan::kUnlistedSwitch, Eden::TileFilter::kNativeSwitch,
                     Eden::TileFilter::kOwnershipSwitch);
        return false;
    }
    return true;
}

int RunApplyMode(const char* command)
{
    if (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kApplySwitch))) {
        std::fprintf(stderr, "tile-filter: apply is off (set %s=1 to apply)\n",
                     Eden::TileFilter::kApplySwitch);
        return 0;
    }
    Eden::TileFilter::ApplyOptions options = ApplyOptionsFromEnv();
    mkdir(options.output_dir.c_str(), 0777);
    if (std::strcmp(command, Eden::TileFilter::kRestoreAllMode) == 0) {
        if (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kRestoreAllSwitch))) {
            std::fprintf(stderr, "tile-filter: restore-all is off (set %s=1 to restore all)\n",
                         Eden::TileFilter::kRestoreAllSwitch);
            return 0;
        }
        return Eden::TileFilter::RunRestoreAll(options);
    }
    if (std::strcmp(command, Eden::TileFilter::kStatusMode) == 0)
        return Eden::TileFilter::RunStatus(options);
    if (std::strcmp(command, Eden::TileFilter::kDisableMode) == 0)
        return Eden::TileFilter::RunDisable(options);
    if (std::strcmp(command, Eden::TileFilter::kRestoreMode) == 0) {
        const char* const operation = std::getenv(Eden::TileFilter::kOperationSwitch);
        if (operation == nullptr || operation[0] == '\0') {
            std::fprintf(stderr, "tile-filter: restore needs %s\n", Eden::TileFilter::kOperationSwitch);
            return 2;
        }
        return Eden::TileFilter::RunApplyRestore(options, operation);
    }
    if (!ReadUnlistedSwitch("apply", options.unlisted_users))
        return 1;
    Eden::VisibilityScan::Catalog catalog;
    if (!Eden::TileFilter::LoadCatalog(std::getenv(Eden::TileFilter::kCatalogSwitch), catalog)) {
        std::fprintf(stderr, "tile-filter: apply refused: catalog unreadable\n");
        return 1;
    }
    std::string csv;
    if (options.cache_path.empty() || !Eden::TileFilter::ReadText(options.matrix_path, csv)) {
        std::fprintf(stderr, "tile-filter: apply refused: matrix or cache path unset or unreadable\n");
        return 1;
    }
    const Eden::VisibilityMatrix::Result parsed = Eden::VisibilityMatrix::Parse(csv);
    if (!parsed.ok) {
        std::fprintf(stderr, "tile-filter: apply refused: matrix rejected: %s\n",
                     Eden::VisibilityMatrix::ErrorName(parsed.error));
        return 1;
    }
    options.operation = "apply-" + std::to_string(static_cast<long long>(std::time(nullptr)));
    const Eden::VisibilityPlan::Mapping mapping = Eden::TileFilter::MapMatrix(
        catalog, parsed.matrix,
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kNativeSwitch)),
        Eden::TileFilter::kForwarderRoot);
    return Eden::TileFilter::RunApplyOnce(options, mapping, catalog.users);
}

std::int64_t MonotonicMs()
{
    struct timespec now {};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

void SleepMs(std::int64_t ms)
{
    struct timespec delay {};
    delay.tv_sec = static_cast<time_t>(ms / 1000);
    delay.tv_nsec = static_cast<long>((ms % 1000) * 1000000);
    nanosleep(&delay, nullptr);
}

// Reads EDEN_TILE_FILTER_SHEET_ENDPOINT once (issue #249). Unset or empty is the export
// endpoint, "gviz" is the gviz endpoint, and any other value is refused.
bool ReadSheetEndpointSwitch(const char* mode, Eden::TileFilter::SheetEndpoint& endpoint)
{
    const char* const value = std::getenv(Eden::TileFilter::kSheetEndpointSwitch);
    if (Eden::TileFilter::ParseSheetEndpoint(value, endpoint))
        return true;
    std::fprintf(stderr, "tile-filter: %s refused: %s must be unset or %s\n", mode,
                 Eden::TileFilter::kSheetEndpointSwitch, Eden::TileFilter::kSheetEndpointGviz);
    return false;
}

// sync runs one step and exits. watch (issue #241) repeats the step until the sentinel file exists.
// The autoload watch start (issue #252) passes on_good_apply, which the watch calls after each good apply,
// and refuse, which logs the reason of a refused start (issue #298).
int RunSyncMode(const char* argv0, bool watch, const std::function<void()>& on_good_apply = {},
                const std::function<void(const std::string&)>& refuse = {})
{
    const char* const name = watch ? Eden::TileFilter::kWatchMode : Eden::TileFilter::kSyncMode;
    // Read once at start, before any work.
    const bool reconcile =
        watch && Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kReconcileSwitch));
    if (!Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kApplySwitch))) {
        std::fprintf(stderr, "tile-filter: %s is off (set %s=1 to apply)\n", name,
                     Eden::TileFilter::kApplySwitch);
        return 0;
    }
    Eden::TileFilter::WatchStartInputs inputs;
    inputs.argv0 = argv0;
    inputs.installed_elfs = Eden::TileFilter::InstalledElfCandidates();
    inputs.fetch_switch = std::getenv(Eden::TileFilter::kFetchSwitch);
    inputs.endpoint_switch = std::getenv(Eden::TileFilter::kSheetEndpointSwitch);
    inputs.unlisted_switch = std::getenv(Eden::VisibilityPlan::kUnlistedSwitch);
    inputs.native = Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kNativeSwitch));
    inputs.ownership =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kOwnershipSwitch));
    inputs.cache_switch = std::getenv(Eden::TileFilter::kCacheSwitch);
    inputs.catalog_switch = std::getenv(Eden::TileFilter::kCatalogSwitch);
    const Eden::TileFilter::WatchStart start = Eden::TileFilter::CheckWatchStart(inputs);
    if (start.refusal != nullptr) {
        std::fprintf(stderr, "tile-filter: %s refused: %s\n", name, start.refusal);
        if (refuse)
            refuse(start.refusal);
        return start.exit_code;
    }
    if (start.fetch_off) {
        std::fprintf(stderr, "tile-filter: %s is off (set %s=1 to fetch)\n", name,
                     Eden::TileFilter::kFetchSwitch);
        return 0;
    }
    const char* const sheet_id = std::getenv(Eden::TileFilter::kSheetIdSwitch);
    const char* const gid = std::getenv(Eden::TileFilter::kGidSwitch);
    const Eden::TileFilter::SheetConfig config = Eden::TileFilter::SheetPs5Config(
        start.endpoint, sheet_id != nullptr ? sheet_id : "", gid != nullptr ? gid : "", start.elf_sha256);
    const Eden::VisibilityScan::Catalog& catalog = start.catalog;
    Eden::TileFilter::SyncContext context;
    context.options = ApplyOptionsFromEnv();
    context.options.unlisted_users = start.unlisted_users;
    mkdir(context.options.output_dir.c_str(), 0777);
    const bool natives =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kNativeSwitch));
    const Eden::TileFilter::SheetClient client(config, Eden::TileFilter::SheetPs5Runtime(config));
    context.users = catalog.users;
    context.fetch = [&client](const Eden::VisibilityPoll::Validators& validators, bool had_failure,
                              int attempt) { return client.Fetch(had_failure, attempt, &validators); };
    context.map = [&catalog, natives](const Eden::VisibilityMatrix::Matrix& matrix) {
        return Eden::TileFilter::MapMatrix(catalog, matrix, natives, Eden::TileFilter::kForwarderRoot);
    };
    context.now_unix = []() -> std::int64_t { return static_cast<std::int64_t>(std::time(nullptr)); };
    context.jitter_permille =
        Eden::VisibilityPoll::JitterPermille(static_cast<std::uint64_t>(std::time(nullptr)));
    if (watch) {
        Eden::TileFilter::WatchContext watch_context;
        watch_context.sync = context;
        watch_context.now_ms = MonotonicMs;
        watch_context.sleep_ms = SleepMs;
        watch_context.jitter_seed = static_cast<std::uint64_t>(std::time(nullptr));
        watch_context.reconcile = reconcile;
        watch_context.on_good_apply = on_good_apply;
        return Eden::TileFilter::RunWatch(watch_context).exit_code;
    }
    Eden::TileFilter::SyncState state;
    return Eden::TileFilter::RunSyncOnce(context, state).exit_code;
}

// The start path of the console autoloader (issue #216): apply-once behind the autoload gate. With
// EDEN_VISIBILITY_AUTOLOAD_WATCH on (issue #252), the start runs watch mode behind the same gate.
int RunAutoloadMode(const char* argv0)
{
    // Read once at start.
    const bool watch =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityAutoload::kWatchSwitch));
    const bool enabled =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityAutoload::kSwitch)) &&
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::TileFilter::kApplySwitch));
    const char* const output = std::getenv(Eden::TileFilter::kOutputSwitch);
    const std::string output_dir = (output != nullptr && output[0] != '\0')
                                       ? output
                                       : Eden::TileFilter::kDefaultOutputDir;
    mkdir(output_dir.c_str(), 0777);
    int retries = 0;
    if (!Eden::VisibilityAutoload::ParseRetries(
            std::getenv(Eden::VisibilityAutoload::kRetriesSwitch), retries)) {
        std::fprintf(stderr, "tile-filter: %s must be a whole number from 1 to %d\n",
                     Eden::VisibilityAutoload::kRetriesSwitch, Eden::VisibilityAutoload::kMaxRetries);
        if (watch)
            Eden::TileFilter::AutoloadReport(output_dir,
                                             {Eden::TileFilter::AutoloadRefusedLine("retries_invalid")});
        return 2;
    }
    if (!enabled)
        std::fprintf(stderr, "tile-filter: autoload is off (set %s=1 and %s=1)\n",
                     Eden::VisibilityAutoload::kSwitch, Eden::TileFilter::kApplySwitch);
    if (watch)
        return Eden::TileFilter::RunAutoloadWatch(
            output_dir, enabled, retries,
            [argv0](const std::function<void()>& on_good_apply,
                    const std::function<void(const std::string&)>& refuse) {
                return RunSyncMode(argv0, true, on_good_apply, refuse);
            });
    return Eden::TileFilter::RunAutoload(output_dir, enabled, retries, []() {
        return RunApplyMode(Eden::TileFilter::kApplyOnceMode);
    });
}

int RunFetchMode(const char* argv0)
{
    std::string elf_sha256;
    if (!Eden::TileFilter::HashRunningElf(argv0, Eden::TileFilter::InstalledElfCandidates(), elf_sha256)) {
        std::fprintf(stderr, "tile-filter: cannot hash the running ELF at %s\n", argv0);
        return 1;
    }
    const char* const sheet_id = std::getenv(Eden::TileFilter::kSheetIdSwitch);
    const char* const gid = std::getenv(Eden::TileFilter::kGidSwitch);
    Eden::TileFilter::SheetEndpoint endpoint = Eden::TileFilter::SheetEndpoint::Export;
    if (!ReadSheetEndpointSwitch(Eden::TileFilter::kFetchMode, endpoint))
        return 2;
    const Eden::TileFilter::SheetConfig config = Eden::TileFilter::SheetPs5Config(
        endpoint, sheet_id != nullptr ? sheet_id : "", gid != nullptr ? gid : "", elf_sha256);
    Eden::TileFilter::SheetClient client(config, Eden::TileFilter::SheetPs5Runtime(config));
    const Eden::TileFilter::FetchOutcome outcome = client.Fetch();
    std::printf("TILE_FILTER fetch result=%s failure=%s\n", outcome.ok ? "ok" : "failed",
                Eden::TileFilter::FailureName(outcome.failure));
    return outcome.ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    Eden::TileFilter::ApplyEnvFiles();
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
    if (std::strcmp(mode, Eden::TileFilter::kSyncMode) == 0) {
        return RunSyncMode(argc > 0 ? argv[0] : "", false);
    }
    if (std::strcmp(mode, Eden::TileFilter::kWatchMode) == 0) {
        return RunSyncMode(argc > 0 ? argv[0] : "", true);
    }
    if (std::strcmp(mode, Eden::TileFilter::kWriteMode) == 0) {
        return RunWriteMode();
    }
    if (std::strcmp(mode, Eden::TileFilter::kMeasureMode) == 0) {
        return RunMeasureMode();
    }
    if (std::strcmp(mode, Eden::TileFilter::kAutoloadMode) == 0) {
        return RunAutoloadMode(argc > 0 ? argv[0] : "");
    }
    if (std::strcmp(mode, Eden::TileFilter::kApplyOnceMode) == 0 ||
        std::strcmp(mode, Eden::TileFilter::kStatusMode) == 0 ||
        std::strcmp(mode, Eden::TileFilter::kDisableMode) == 0 ||
        std::strcmp(mode, Eden::TileFilter::kRestoreMode) == 0 ||
        std::strcmp(mode, Eden::TileFilter::kRestoreAllMode) == 0) {
        return RunApplyMode(mode);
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
    options.visibility_allowlist =
        Eden::VisibilityScan::SwitchEnabled(std::getenv(Eden::VisibilityPlan::kAllowlistSwitch));
    if (!ReadUnlistedSwitch(Eden::TileFilter::kInspectMode, options.visibility_unlisted))
        return 1;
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
