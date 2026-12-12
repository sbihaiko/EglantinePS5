// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "common/common_types.h"
#include "video_core/nx2_render_follower.h"

// EDEN_PROFILE=1 (off by default): one line per second while the app renders, with the time spent
// in each phase of the render packet and the longest single call:
//
//   EDEN_PROFILE now window_ms=1000.000 packet-play_ms=... packet-play_calls=... ...
//       longest_ms=... longest_phase=packet-play
//
// The phases are Nx2RenderFollower::Site values, and SiteName gives their names, so a phase means
// the same thing here and in the EDEN_NX2_FOLLOWER_TRACE line. A phase opens where the render path
// notes its site and closes where the path notes the next one; the packet body (packet-play or
// dispatch-play) closes when the packet ends. A call is one stretch in the phase; a packet body
// that resumes after a wait is the same call, so packet-play_calls counts packets.
//
// Fields are fixed and never reorder, every phase appears in every line, and a total is the sum
// of the window's calls. The switch is read once at start (VideoCore::CreateGPU), and with it off
// a hook is one test of a flag. The plain (non-follower) draw and dispatch paths note their sites
// only when EDEN_PROFILE is on and EDEN_PROFILE_PLAIN_PATH is not 0; the latter is on by default,
// so EDEN_PROFILE=1 alone answers in the configuration the owner runs (render follower off).
namespace VideoCommon::EdenProfile {

using Site = Nx2RenderFollower::Site;

/// The number of Site values, None included.
inline constexpr size_t SiteCount = static_cast<size_t>(Site::DispatchPlay) + 1;

/// The window a line reports. A line prints at the first phase change after it ends.
inline constexpr u64 ReportWindowNs = 1'000'000'000;

/// EDEN_PROFILE's value, off by default. Read once by ReadSwitch; a test sets it directly.
inline bool g_enabled = false;

/// Whether the plain path notes its sites, off until ReadSwitch resolves it. EDEN_PROFILE=1 alone
/// turns it on with the render follower off, and EDEN_PROFILE_PLAIN_PATH=0 turns it off without
/// turning the profiler off. Read once by ReadSwitch.
inline bool g_plain_path = false;

/// The one decision ReadSwitch makes for the plain path, so a host test covers it without the
/// environment.
[[nodiscard]] inline bool PlainPathEnabledFrom(const char* profile, const char* plain) noexcept {
    const bool enabled = profile != nullptr && profile[0] != '0';
    return enabled && (plain == nullptr || plain[0] != '0');
}

/// Called by VideoCore::CreateGPU, once. Like the other EDEN_* switches, a value that starts with
/// '0' turns it off. The plain-path value comes from PlainPathEnabledFrom, so the decision the
/// host test covers is the decision the binary makes.
inline void ReadSwitch() noexcept {
    const char* const profile = std::getenv("EDEN_PROFILE");
    const char* const plain = std::getenv("EDEN_PROFILE_PLAIN_PATH");
    g_enabled = profile != nullptr && profile[0] != '0';
    g_plain_path = PlainPathEnabledFrom(profile, plain);
}

[[nodiscard]] inline bool Enabled() noexcept {
    return g_enabled;
}

/// Whether the plain (non-follower) path notes its sites. One test of a flag, so the notes cost
/// nothing when EDEN_PROFILE is off.
[[nodiscard]] inline bool PlainPathEnabled() noexcept {
    return g_enabled && g_plain_path;
}

/// The production clock: steady nanoseconds, one base for every line.
struct SteadyClock {
    [[nodiscard]] static u64 now() noexcept {
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
    }
};

using Sink = void (*)(void* user, const char* line);

inline void StderrSink(void* /*user*/, const char* line) noexcept {
    std::fprintf(stderr, "%s\n", line);
}

/// Whether a site is the packet body that a leaf wait suspends: the render path notes the body
/// again when the wait ends, and that resume is not a new call.
[[nodiscard]] constexpr bool IsContainer(Site site) noexcept {
    return site == Site::PacketPlay || site == Site::DispatchPlay;
}

/// Measures the phases of one render thread. The render thread owns every call, so the counters
/// need no lock. Clock is a type with a static now() in nanoseconds, so a host test moves time.
template <typename Clock = SteadyClock>
class Profiler {
public:
    Profiler() noexcept = default;

    explicit Profiler(Sink sink_, void* sink_user_ = nullptr) noexcept
        : sink{sink_}, sink_user{sink_user_} {}

    /// Opens a phase: the open one closes first, and a line prints when the window ended. A site
    /// equal to the suspended packet body resumes it, and is not a new call.
    void Enter(Site site) noexcept {
        if (!Enabled() || site == Site::None) {
            return;
        }
        const u64 at = Clock::now();
        const Site closed = CloseSpan(at);
        ReportIfDue(at);
        if (site == container) {
            container = Site::None;
        } else {
            ++calls[static_cast<size_t>(site)];
            if (IsContainer(closed)) {
                container = closed;
            }
        }
        current = site;
        span_start = at;
    }

    /// Closes the open phase: the packet ended, or a stretch outside every phase begins.
    void Leave() noexcept {
        if (!Enabled()) {
            return;
        }
        const u64 at = Clock::now();
        CloseSpan(at);
        container = Site::None;
        ReportIfDue(at);
    }

    /// Prints the window's line when a second or more has passed since it started. True when it
    /// printed.
    bool Report() noexcept {
        if (!Enabled()) {
            return false;
        }
        return ReportIfDue(Clock::now());
    }

private:
    /// Adds the open span to its phase and returns the site it closed (None when none is open).
    Site CloseSpan(u64 at) noexcept {
        const Site closed = current;
        if (closed == Site::None) {
            return Site::None;
        }
        const size_t index = static_cast<size_t>(closed);
        const u64 elapsed = at > span_start ? at - span_start : 0;
        total_ns[index] += elapsed;
        if (elapsed > longest_ns) {
            longest_ns = elapsed;
            longest = closed;
        }
        current = Site::None;
        return closed;
    }

    bool ReportIfDue(u64 at) noexcept {
        if (at < window_start) {
            // The clock went back (a fake clock in a test): the window starts again.
            window_start = at;
            return false;
        }
        if (at - window_start < ReportWindowNs) {
            return false;
        }
        ReportLine(at);
        Reset(at);
        return true;
    }

    /// One line: the window, then every phase's total and call count in Site order, then the
    /// longest call. Fields are fixed and never reorder.
    void ReportLine(u64 at) noexcept {
        const auto to_ms = [](u64 ns) { return static_cast<double>(ns) / 1'000'000.0; };
        char line[1024];
        int used = std::snprintf(line, sizeof(line), "EDEN_PROFILE now window_ms=%.3f",
                                 to_ms(at - window_start));
        if (used < 0) {
            return;
        }
        for (size_t i = 1; i < SiteCount; ++i) {
            if (static_cast<size_t>(used) >= sizeof(line)) {
                break;
            }
            const char* const name = Nx2RenderFollower::SiteName(static_cast<Site>(i));
            const int written = std::snprintf(line + used, sizeof(line) - static_cast<size_t>(used),
                                              " %s_ms=%.3f %s_calls=%llu", name, to_ms(total_ns[i]),
                                              name, static_cast<unsigned long long>(calls[i]));
            if (written < 0) {
                line[static_cast<size_t>(used)] = '\0';
                break;
            }
            used += written;
            if (static_cast<size_t>(used) >= sizeof(line)) {
                used = static_cast<int>(sizeof(line)) - 1;
                line[used] = '\0';
            }
        }
        if (static_cast<size_t>(used) < sizeof(line)) {
            std::snprintf(line + used, sizeof(line) - static_cast<size_t>(used),
                          " longest_ms=%.3f longest_phase=%s", to_ms(longest_ns),
                          Nx2RenderFollower::SiteName(longest));
        }
        if (sink != nullptr) {
            sink(sink_user, line);
        } else {
            StderrSink(sink_user, line);
        }
    }

    void Reset(u64 at) noexcept {
        total_ns.fill(0);
        calls.fill(0);
        longest_ns = 0;
        longest = Site::None;
        window_start = at;
    }

    Sink sink{};
    void* sink_user{};
    u64 window_start{Clock::now()};
    Site current{Site::None};
    Site container{Site::None};
    u64 span_start{};
    std::array<u64, SiteCount> total_ns{};
    std::array<u64, SiteCount> calls{};
    u64 longest_ns{};
    Site longest{Site::None};
};

/// The one profiler of the render thread, made at the first noted site. With the switch off no
/// caller reaches it.
[[nodiscard]] inline Profiler<>& Global() noexcept {
    static Profiler<> instance;
    return instance;
}

/// GPURender notes a site: the previous phase closes and this one opens.
inline void EnterSite(Site site) noexcept {
    if (Enabled()) {
        Global().Enter(site);
    }
}

/// The packet ended: its phase closes.
inline void LeaveSite() noexcept {
    if (Enabled()) {
        Global().Leave();
    }
}

} // namespace VideoCommon::EdenProfile
