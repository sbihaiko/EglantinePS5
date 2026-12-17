// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include "common/common_types.h"
#include "common/logging.h"

// EDEN_PS5_DRAIN_STATS=1: GpuSplit drains per DrainSite per second, with the wait time of each
// site, and the per-draw cost of UpdateViewportsState and GraphicsPipeline::ConfigureImpl. Off by
// default, read once at start, and it changes no existing log field.
namespace VideoCommon::DrainStats {

inline constexpr size_t SiteCount = 20;

inline constexpr std::array<const char*, SiteCount> site_names{
    "other",       "fetch-drain",    "acquire",       "semaphore-flush", "fence-release",
    "list-writers", "list-copies",   "list-sync",     "list-flush",      "macro-dma-read",
    "macro-dma-writes", "macro-dma-flush", "gp-sync-fence", "map",         "front-start",
    "front-verify", "ring-full",     "back-register", "back-code",       "safe-read"};

[[nodiscard]] inline bool ParseSwitch(const char* value) noexcept {
    return value != nullptr && std::strcmp(value, "1") == 0;
}

inline std::atomic<bool> g_enabled{ParseSwitch(std::getenv("EDEN_PS5_DRAIN_STATS"))};

/// Called by VideoCore::CreateGPU: the frontend sets env.txt after static initialization.
inline void ReadSwitch() {
    g_enabled.store(ParseSwitch(std::getenv("EDEN_PS5_DRAIN_STATS")), std::memory_order_relaxed);
}

[[nodiscard]] inline bool Enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}

/// The counts and times of one reporting window.
struct Window {
    std::array<u64, SiteCount> waits{};
    std::array<u64, SiteCount> wait_ns{};
    u64 viewport_calls{};
    u64 viewport_skipped{};
    /// Time spent in UpdateViewportsState calls that did work.
    u64 viewport_work_ns{};
    u64 configure_calls{};
    u64 configure_skipped{};
    /// Time spent in GraphicsPipeline::ConfigureImpl calls that did work.
    u64 configure_work_ns{};
    double seconds{1.0};
};

/// Drains and function cost counted since the last Take.
struct Counters {
    std::array<std::atomic<u64>, SiteCount> waits{};
    std::array<std::atomic<u64>, SiteCount> wait_ns{};
    std::atomic<u64> viewport_calls{};
    std::atomic<u64> viewport_skipped{};
    std::atomic<u64> viewport_work_ns{};
    std::atomic<u64> configure_calls{};
    std::atomic<u64> configure_skipped{};
    std::atomic<u64> configure_work_ns{};

    void AddWait(size_t site, u64 ns) noexcept {
        if (site >= SiteCount) {
            return;
        }
        waits[site].fetch_add(1, std::memory_order_relaxed);
        wait_ns[site].fetch_add(ns, std::memory_order_relaxed);
    }

    void AddViewport(u64 ns, bool skipped) noexcept {
        viewport_calls.fetch_add(1, std::memory_order_relaxed);
        if (skipped) {
            viewport_skipped.fetch_add(1, std::memory_order_relaxed);
        } else {
            viewport_work_ns.fetch_add(ns, std::memory_order_relaxed);
        }
    }

    void AddConfigure(u64 ns, bool skipped) noexcept {
        configure_calls.fetch_add(1, std::memory_order_relaxed);
        if (skipped) {
            configure_skipped.fetch_add(1, std::memory_order_relaxed);
        } else {
            configure_work_ns.fetch_add(ns, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] Window Take() noexcept {
        Window window;
        for (size_t site = 0; site < SiteCount; ++site) {
            window.waits[site] = waits[site].exchange(0, std::memory_order_relaxed);
            window.wait_ns[site] = wait_ns[site].exchange(0, std::memory_order_relaxed);
        }
        window.viewport_calls = viewport_calls.exchange(0, std::memory_order_relaxed);
        window.viewport_skipped = viewport_skipped.exchange(0, std::memory_order_relaxed);
        window.viewport_work_ns = viewport_work_ns.exchange(0, std::memory_order_relaxed);
        window.configure_calls = configure_calls.exchange(0, std::memory_order_relaxed);
        window.configure_skipped = configure_skipped.exchange(0, std::memory_order_relaxed);
        window.configure_work_ns = configure_work_ns.exchange(0, std::memory_order_relaxed);
        return window;
    }
};

inline Counters g_counters;

[[nodiscard]] inline std::string FormatWindow(const Window& window) {
    std::string line = fmt::format("GpuSplit drains in {:.2f} s by site:", window.seconds);
    for (size_t site = 0; site < SiteCount; ++site) {
        line += fmt::format(" {}={}/{:.3f}ms", site_names[site], window.waits[site],
                            static_cast<double>(window.wait_ns[site]) / 1'000'000.0);
    }
    const auto average_us = [](u64 ns, u64 calls) {
        return calls == 0 ? 0.0
                          : static_cast<double>(ns) / (static_cast<double>(calls) * 1'000.0);
    };
    const u64 viewport_work = window.viewport_calls - window.viewport_skipped;
    const u64 configure_work = window.configure_calls - window.configure_skipped;
    line += fmt::format(
        " | viewports calls={} skipped={} work_us={:.2f} | configure calls={} skipped={} "
        "work_us={:.2f}",
        window.viewport_calls, window.viewport_skipped,
        average_us(window.viewport_work_ns, viewport_work), window.configure_calls,
        window.configure_skipped, average_us(window.configure_work_ns, configure_work));
    return line;
}

/// Logs the window when one second passed since the previous report. Any thread may call it.
inline void MaybeReport() {
    if (!Enabled()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    const u64 now_ns = static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
            .count());
    static std::atomic<u64> last_report_ns{0};
    u64 last = last_report_ns.load(std::memory_order_relaxed);
    if (last == 0) {
        last_report_ns.compare_exchange_strong(last, now_ns, std::memory_order_relaxed);
        return;
    }
    constexpr u64 ReportIntervalNs = 1'000'000'000ULL;
    if (now_ns >= last && now_ns - last < ReportIntervalNs) {
        return;
    }
    if (!last_report_ns.compare_exchange_strong(last, now_ns, std::memory_order_relaxed)) {
        return;
    }
    Window window = g_counters.Take();
    window.seconds = now_ns >= last ? static_cast<double>(now_ns - last) / 1'000'000'000.0
                                    : 1.0;
    LOG_INFO(HW_GPU, "{}", FormatWindow(window));
}

/// Counts one waited drain and its wait time, when the switch is on.
inline void AddWait(size_t site, u64 ns) noexcept {
    if (!Enabled()) {
        return;
    }
    g_counters.AddWait(site, ns);
}

/// What one counted drain wait measures and which stats it feeds.
struct WaitPlan {
    bool time{};
    bool acquire{};
    bool drain{};
};

/// Acquire stats follow the profile counting; drain stats follow the switch.
[[nodiscard]] inline WaitPlan PlanWait(bool acquire_counting, bool stats) noexcept {
    return WaitPlan{acquire_counting || stats, acquire_counting, stats};
}

enum class CostKind : u8 {
    Viewports,
    Configure,
};

/// Measures one UpdateViewportsState or ConfigureImpl call and counts it, when the switch is on.
class CostTimer {
public:
    explicit CostTimer(CostKind kind_) : kind{kind_}, active{Enabled()} {
        if (active) {
            start = std::chrono::steady_clock::now();
        }
    }

    CostTimer(const CostTimer&) = delete;
    CostTimer& operator=(const CostTimer&) = delete;

    /// The call took the skip path and did no work.
    void Skip() noexcept {
        skipped = true;
    }

    ~CostTimer() {
        if (!active) {
            return;
        }
        const u64 ns = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start)
                .count());
        if (kind == CostKind::Viewports) {
            g_counters.AddViewport(ns, skipped);
        } else {
            g_counters.AddConfigure(ns, skipped);
        }
        MaybeReport();
    }

private:
    CostKind kind;
    bool active{};
    bool skipped{};
    std::chrono::steady_clock::time_point start{};
};

} // namespace VideoCommon::DrainStats
