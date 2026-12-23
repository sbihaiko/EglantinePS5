// SPDX-License-Identifier: GPL-3.0-or-later
// File adapter of the autoload start gate (spec #195, issue #216). The counter and the log sit in the
// output directory beside the apply-disabled sentinel. The gate logic is in visibility_autoload.h.
#pragma once
#include "switch.h"
#include "tile_files.h"
#include "../visibility_autoload.h"

#include <sys/stat.h>

#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Eden::TileFilter {

class AutoloadFileStore final : public VisibilityAutoload::Store {
public:
    explicit AutoloadFileStore(std::string output_dir) : output_dir_(std::move(output_dir)) {}

    bool SentinelPresent() override {
        struct stat info {};
        return stat((output_dir_ + "/" + kApplySentinelFile).c_str(), &info) == 0;
    }

    bool ReadCounter(std::string& text, bool& present) override {
        const std::string path = output_dir_ + "/" + kAutoloadCounterFile;
        struct stat info {};
        if (stat(path.c_str(), &info) != 0) {
            present = false;
            text.clear();
            return true;
        }
        present = true;
        text.clear();
        return S_ISREG(info.st_mode) && ReadText(path, text);
    }

    bool WriteCounter(const std::string& text) override {
        return WriteDurable(output_dir_ + "/" + kAutoloadCounterFile, text);
    }

private:
    std::string output_dir_;
};

inline void AutoloadReport(const std::string& output_dir, const std::vector<std::string>& lines) {
    for (const std::string& line : lines)
        std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    std::FILE* file = std::fopen((output_dir + "/" + kAutoloadLogFile).c_str(), "ab");
    if (file == nullptr)
        return;
    for (const std::string& line : lines)
        std::fprintf(file, "%s\n", line.c_str());
    std::fclose(file);
}

inline std::string AutoloadGateLine(const VisibilityAutoload::Decision& decision) {
    return std::string("TILE_FILTER autoload gate=") + VisibilityAutoload::GateName(decision.gate) +
           " failed_starts=" + std::to_string(decision.failed_starts) +
           " retries=" + std::to_string(decision.retries);
}

inline std::string AutoloadRefusedLine(const std::string& reason) {
    return "TILE_FILTER autoload refused reason=" + reason;
}

// One autoload start. The off gate and the sentinel exit 0, since they are deliberate. A stop at the
// bound and a counter fault exit 1. A start that runs exits with the run's code.
template <typename Run>
int RunAutoload(const std::string& output_dir, bool enabled, int retries, Run&& run) {
    namespace VL = VisibilityAutoload;
    AutoloadFileStore store(output_dir);
    const VL::Decision decision = VL::Begin(store, enabled, retries);
    std::vector<std::string> lines;
    lines.push_back(AutoloadGateLine(decision));
    if (decision.gate != VL::Gate::start) {
        AutoloadReport(output_dir, lines);
        return (decision.gate == VL::Gate::off || decision.gate == VL::Gate::sentinel) ? 0 : 1;
    }
    AutoloadReport(output_dir, lines);
    const int exit_code = run();
    const bool reset = exit_code == 0 && VL::Finish(store, true);
    AutoloadReport(output_dir,
                   {std::string("TILE_FILTER autoload result=") + (exit_code == 0 ? "ok" : "failed") +
                    " exit=" + std::to_string(exit_code) + " counter=" +
                    (exit_code == 0 ? (reset ? "reset" : "reset_failed") : "kept")});
    return exit_code;
}

// One autoload start that enters watch mode (issue #252). The gate and its exit codes are those of
// RunAutoload. After the gate line, the start appends one line that names the mode. run receives the
// callback of the first good apply, which resets the counter, and a refuse callback that logs the reason
// of a refusal before run returns (issue #298). A refused gate and an exit 1 or 2 with no named reason
// log the reason too. The result line follows when the watch ends. A watch that ends with no good apply
// keeps the counter.
template <typename Run>
int RunAutoloadWatch(const std::string& output_dir, bool enabled, int retries, Run&& run) {
    namespace VL = VisibilityAutoload;
    AutoloadFileStore store(output_dir);
    const VL::Decision decision = VL::Begin(store, enabled, retries);
    AutoloadReport(output_dir, {AutoloadGateLine(decision)});
    if (decision.gate != VL::Gate::start) {
        if (decision.gate == VL::Gate::off || decision.gate == VL::Gate::sentinel) return 0;
        AutoloadReport(output_dir, {AutoloadRefusedLine(VL::GateName(decision.gate))});
        return 1;
    }
    AutoloadReport(output_dir, {"TILE_FILTER autoload mode=watch"});
    bool attempted = false;
    bool reset = false;
    bool refused = false;
    const std::function<void()> on_good_apply = [&store, &attempted, &reset]() {
        if (attempted) return;
        attempted = true;
        reset = VL::Finish(store, true);
    };
    const std::function<void(const std::string&)> refuse = [&output_dir, &refused](const std::string& reason) {
        refused = true;
        AutoloadReport(output_dir, {AutoloadRefusedLine(reason)});
    };
    const int exit_code = run(on_good_apply, refuse);
    if ((exit_code == 1 || exit_code == 2) && !refused)
        AutoloadReport(output_dir, {AutoloadRefusedLine("watch_failed")});
    AutoloadReport(output_dir,
                   {std::string("TILE_FILTER autoload result=") + (exit_code == 0 ? "ok" : "failed") +
                    " exit=" + std::to_string(exit_code) + " counter=" +
                    (attempted ? (reset ? "reset" : "reset_failed") : "kept")});
    return exit_code;
}

} // namespace Eden::TileFilter
