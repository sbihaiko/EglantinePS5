// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#include "common/common_types.h"

namespace Vulkan {

enum class SubmitSiteKind : u8 { Submit, Finish, Deferred };

/// One call site of a submission, keyed by the pointers of its file name and cause.
struct SubmitSite {
    const char* file;
    u32 line;
    const char* cause;
    SubmitSiteKind kind;
    u64 count;
};

/// Fixed-size count of submissions by call site (EDEN_NX2_SUBMIT_SITES, issue #115). It does not
/// allocate and does not lock: the caller holds the lock.
class SubmitSiteTable {
public:
    static constexpr size_t MaxSites = 64;

    struct Snapshot {
        std::array<SubmitSite, MaxSites> sites;
        size_t used;
        u64 dropped;
        /// Totals by SubmitSiteKind.
        std::array<u64, 3> totals;
    };

    void Count(SubmitSiteKind kind, const char* file, u32 line, const char* cause) noexcept {
        for (size_t i = 0; i < used; ++i) {
            SubmitSite& site = sites[i];
            if (site.line == line && site.kind == kind && site.cause == cause &&
                site.file == file) {
                ++site.count;
                return;
            }
        }
        if (used == MaxSites) {
            ++dropped;
            return;
        }
        sites[used++] = SubmitSite{file, line, cause, kind, 1};
    }

    /// Returns the sites by count, largest first, and empties the table.
    [[nodiscard]] Snapshot Take() noexcept {
        Snapshot snapshot{};
        std::copy_n(sites.begin(), used, snapshot.sites.begin());
        snapshot.used = used;
        snapshot.dropped = dropped;
        used = 0;
        dropped = 0;
        std::sort(snapshot.sites.begin(), snapshot.sites.begin() + snapshot.used,
                  [](const SubmitSite& a, const SubmitSite& b) { return a.count > b.count; });
        for (size_t i = 0; i < snapshot.used; ++i) {
            snapshot.totals[static_cast<size_t>(snapshot.sites[i].kind)] += snapshot.sites[i].count;
        }
        return snapshot;
    }

private:
    std::array<SubmitSite, MaxSites> sites{};
    size_t used = 0;
    u64 dropped = 0;
};

/// The file name without its directories.
[[nodiscard]] constexpr std::string_view SubmitSiteFileName(std::string_view path) noexcept {
    if (const auto slash = path.find_last_of("/\\"); slash != std::string_view::npos) {
        path.remove_prefix(slash + 1);
    }
    return path;
}

} // namespace Vulkan
