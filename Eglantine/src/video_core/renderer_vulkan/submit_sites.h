// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <optional>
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
        /// Totals by SubmitSiteKind, including the events of the sites past MaxSites.
        std::array<u64, 3> totals;
    };

    void Count(SubmitSiteKind kind, const char* file, u32 line, const char* cause) noexcept {
        // A site past MaxSites has no line of its own, but its event still reaches the totals.
        ++totals[static_cast<size_t>(kind)];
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
        snapshot.totals = totals;
        used = 0;
        dropped = 0;
        totals = {};
        std::sort(snapshot.sites.begin(), snapshot.sites.begin() + snapshot.used,
                  [](const SubmitSite& a, const SubmitSite& b) { return a.count > b.count; });
        return snapshot;
    }

private:
    std::array<SubmitSite, MaxSites> sites{};
    std::array<u64, 3> totals{};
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

/// Submissions a presented frame, or none when the window presented no frame.
[[nodiscard]] constexpr std::optional<double> SubmitSitePerFrame(u64 count, u64 frames) noexcept {
    if (frames == 0) {
        return std::nullopt;
    }
    return static_cast<double>(count) / static_cast<double>(frames);
}

/// The sites a report prints one by one, and the rest folded into one "other" line.
struct SubmitSiteFold {
    size_t shown;
    size_t other_sites;
    u64 other_count;
};

/// Keeps the first `top` sites of a snapshot (largest first) and folds the rest.
[[nodiscard]] constexpr SubmitSiteFold FoldSubmitSites(const SubmitSiteTable::Snapshot& snapshot,
                                                       size_t top) noexcept {
    SubmitSiteFold fold{std::min(snapshot.used, top), 0, 0};
    for (size_t i = fold.shown; i < snapshot.used; ++i) {
        ++fold.other_sites;
        fold.other_count += snapshot.sites[i].count;
    }
    return fold;
}

/// What a report covers besides the table.
struct SubmitSiteWindow {
    u64 window_ns;
    /// Frames presented in the window.
    u64 frames;
    /// Submissions that carried the upload command buffer too.
    u64 with_upload;
    /// vkQueueSubmit calls that returned VK_SUCCESS (the Vulkan worker; may lag the window).
    u64 queue_submits;
};

/// Sites a report prints one by one; the others share one "other" line.
inline constexpr size_t SubmitSiteReportTop = 16;
/// Room for the total line and 17 site lines with long causes.
inline constexpr size_t SubmitSiteReportSize = 4096;

#if defined(__GNUC__) || defined(__clang__)
#define EDEN_SUBMIT_SITES_PRINTF(format_index, first)                                              \
    __attribute__((format(printf, format_index, first)))
#else
#define EDEN_SUBMIT_SITES_PRINTF(format_index, first)
#endif

/// Appends one whole line to a report of `limit` bytes. Once a line does not fit, `cut` is set
/// and nothing more is appended.
EDEN_SUBMIT_SITES_PRINTF(5, 6)
inline void AppendSubmitSiteLine(char* out, size_t limit, size_t& used, bool& cut,
                                 const char* format, ...) noexcept {
    if (cut) {
        return;
    }
    const size_t room = limit - used;
    va_list arguments;
    va_start(arguments, format);
    const int written = std::vsnprintf(out + used, room, format, arguments);
    va_end(arguments);
    if (written < 0 || static_cast<size_t>(written) >= room) {
        cut = true;
        return;
    }
    used += static_cast<size_t>(written);
}

#undef EDEN_SUBMIT_SITES_PRINTF

/// Formats the whole EDEN_NX2_SUBMIT_SITES report into `out`, so that one write prints it.
/// Returns the bytes used; a full buffer keeps whole lines only and ends in a cut marker.
inline size_t FormatSubmitSites(char* out, size_t size, const SubmitSiteTable::Snapshot& snapshot,
                                const SubmitSiteWindow& window) noexcept {
    static constexpr const char* KindNames[] = {"submit", "finish", "deferred"};
    static constexpr const char* Cut = "EDEN_SUBMIT_SITES_CUT\n";
    static constexpr size_t CutSize = std::string_view{Cut}.size();
    if (size <= CutSize) {
        return 0;
    }
    const double seconds = static_cast<double>(window.window_ns) / 1e9;
    const double per_s_scale = seconds > 0.0 ? 1.0 / seconds : 0.0;
    size_t used = 0;
    bool cut = false;
    const size_t limit = size - CutSize;
    // Prints "-" for a window without frames.
    char per_frame[32];
    const auto format_per_frame = [&](u64 count) -> const char* {
        const auto value = SubmitSitePerFrame(count, window.frames);
        if (!value) {
            return "-";
        }
        std::snprintf(per_frame, sizeof(per_frame), "%.2f", *value);
        return per_frame;
    };
    const u64 submits = snapshot.totals[static_cast<size_t>(SubmitSiteKind::Submit)];
    const u64 finishes = snapshot.totals[static_cast<size_t>(SubmitSiteKind::Finish)];
    AppendSubmitSiteLine(
        out, limit, used, cut,
        "EDEN_SUBMIT_SITES window_ms=%.0f frames=%llu submits=%llu finishes=%llu "
        "per_frame=%s deferred=%llu with_upload=%llu queue_submits=%llu sites_dropped=%llu\n",
        seconds * 1e3, static_cast<unsigned long long>(window.frames),
        static_cast<unsigned long long>(submits), static_cast<unsigned long long>(finishes),
        format_per_frame(submits + finishes),
        static_cast<unsigned long long>(
            snapshot.totals[static_cast<size_t>(SubmitSiteKind::Deferred)]),
        static_cast<unsigned long long>(window.with_upload),
        static_cast<unsigned long long>(window.queue_submits),
        static_cast<unsigned long long>(snapshot.dropped));
    const SubmitSiteFold fold = FoldSubmitSites(snapshot, SubmitSiteReportTop);
    for (size_t i = 0; i < fold.shown; ++i) {
        const SubmitSite& site = snapshot.sites[i];
        const std::string_view name = SubmitSiteFileName(site.file);
        AppendSubmitSiteLine(
            out, limit, used, cut,
            "EDEN_SUBMIT_SITE kind=%s per_s=%.1f per_frame=%s count=%llu site=%.*s:%u "
            "cause=%s\n",
            KindNames[static_cast<size_t>(site.kind)],
            static_cast<double>(site.count) * per_s_scale, format_per_frame(site.count),
            static_cast<unsigned long long>(site.count), static_cast<int>(name.size()), name.data(),
            site.line, site.cause != nullptr ? site.cause : "-");
    }
    if (fold.other_sites != 0) {
        AppendSubmitSiteLine(
            out, limit, used, cut,
            "EDEN_SUBMIT_SITE kind=other per_s=%.1f per_frame=%s count=%llu sites=%zu\n",
            static_cast<double>(fold.other_count) * per_s_scale, format_per_frame(fold.other_count),
            static_cast<unsigned long long>(fold.other_count), fold.other_sites);
    }
    if (cut) {
        std::memcpy(out + used, Cut, CutSize);
        used += CutSize;
    }
    return used;
}

} // namespace Vulkan
