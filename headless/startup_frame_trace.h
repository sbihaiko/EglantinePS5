// SPDX-License-Identifier: GPL-3.0-or-later
// Startup frame trace (EDEN_STARTUP_FRAME_TRACE): for the shortcut fade spike (#225), the time of
// the process start, the first frame the app presents (the loading screen or the game) and the
// first game frame, with the elapsed time from process entry. The switch is read once at start
// after env.txt applies, and unset, empty or "0" leaves it off, so a release build says nothing.
// This header holds the switch, the once-only state and the line format so host tests can reach
// them; the app calls the global wrappers from main, the OpenGL context and the Vulkan renderer.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "env_file.h"

namespace Eden::StartupFrameTrace {

inline constexpr const char* kSwitch = "EDEN_STARTUP_FRAME_TRACE";
inline constexpr const char* kPrefix = "EDEN_STARTUP_FRAME";

// The switch follows env_file.h: set, non-empty and not "0" turns the trace on.
inline bool SwitchEnabled(const char* value) noexcept {
    return EnvFile::Truthy(value);
}

// Whole milliseconds from process entry to now, never negative.
inline long long ElapsedMs(long long start_ns, long long now_ns) noexcept {
    const long long elapsed = now_ns - start_ns;
    return elapsed > 0 ? elapsed / 1000000 : 0;
}

inline std::string ProcessStartText(long long mono_ns) {
    return std::string{kPrefix} + " event=process_start mono_ns=" + std::to_string(mono_ns);
}

inline std::string FirstPresentText(const char* backend, const char* phase, long long elapsed_ms,
                                    long long mono_ns) {
    std::string line = std::string{kPrefix} + " event=first_present backend=";
    line += backend;
    line += " phase=";
    line += phase;
    line += " elapsed_ms=" + std::to_string(elapsed_ms);
    line += " mono_ns=" + std::to_string(mono_ns);
    return line;
}

inline std::string FirstGameFrameText(const char* backend, long long elapsed_ms, long long mono_ns) {
    std::string line = std::string{kPrefix} + " event=first_game_frame backend=";
    line += backend;
    line += " elapsed_ms=" + std::to_string(elapsed_ms);
    line += " mono_ns=" + std::to_string(mono_ns);
    return line;
}

// One trace's state: whether the switch is on, the process-entry time, and which events have been
// written. Each event is written once, whichever thread presents first. The app uses Global();
// the host check makes its own.
class Recorder {
public:
    void SetEnabled(bool enabled) noexcept {
        enabled_.store(enabled, std::memory_order_relaxed);
    }
    bool Enabled() const noexcept {
        return enabled_.load(std::memory_order_relaxed);
    }
    // The time at process entry: the first call wins, so a later call does not move the origin.
    void MarkProcessStart(long long now_ns) noexcept {
        long long expected = 0;
        start_ns_.compare_exchange_strong(expected, now_ns, std::memory_order_relaxed);
    }
    long long StartNanos() const noexcept {
        return start_ns_.load(std::memory_order_relaxed);
    }
    // The process-start line: written once when enabled, after the switch is read.
    std::string ProcessStartLine() {
        if (!Enabled()) return {};
        if (process_logged_.exchange(true, std::memory_order_relaxed)) return {};
        return ProcessStartText(StartNanos());
    }
    // A presented frame: "loading" or "game". The first one is named first_present.
    std::string Presented(const char* backend, const char* phase, long long now_ns) {
        if (!Enabled()) return {};
        if (presented_logged_.exchange(true, std::memory_order_relaxed)) return {};
        return FirstPresentText(backend, phase, ElapsedMs(StartNanos(), now_ns), now_ns);
    }
    // The first game frame, after any loading frame of the same session.
    std::string FirstGameFrame(const char* backend, long long now_ns) {
        if (!Enabled()) return {};
        if (game_logged_.exchange(true, std::memory_order_relaxed)) return {};
        return FirstGameFrameText(backend, ElapsedMs(StartNanos(), now_ns), now_ns);
    }

private:
    std::atomic<bool> enabled_{false};
    std::atomic<bool> process_logged_{false};
    std::atomic<bool> presented_logged_{false};
    std::atomic<bool> game_logged_{false};
    std::atomic<long long> start_ns_{0};
};

inline Recorder& Global() {
    static Recorder recorder;
    return recorder;
}

inline long long NowNanos() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline void EmitLine(const std::string& line) {
    if (line.empty()) return;
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

// Called at process entry, before env.txt applies, to keep the start time of the elapsed field.
inline void MarkProcessStart(long long now_ns) {
    Global().MarkProcessStart(now_ns);
}

// Reads EDEN_STARTUP_FRAME_TRACE once, after env.txt applies, and writes the process-start line
// when it is on.
inline void ReadSwitch() {
    Global().SetEnabled(SwitchEnabled(std::getenv(kSwitch)));
    EmitLine(Global().ProcessStartLine());
}

// Called after a frame is presented: backend is "Vulkan" or "OpenGL", phase is "loading" or "game".
inline void FramePresented(const char* backend, const char* phase) {
    EmitLine(Global().Presented(backend, phase, NowNanos()));
}

// Called after the first game frame is presented.
inline void FirstGameFrameShown(const char* backend) {
    EmitLine(Global().FirstGameFrame(backend, NowNanos()));
}

} // namespace Eden::StartupFrameTrace
