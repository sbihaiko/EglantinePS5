// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 AudioOut window counters (EDEN_AUDIO_WINDOW, issue #244).
//
// With EDEN_AUDIO_WINDOW=1 the AudioOut worker prints one line on stderr about every 5 s, next to
// EDEN_CPU_FRAME:
//
//   EDEN_AUDIO_WINDOW window_ms=5000 calls=938 late=0 max_gap_ms=5.61 empty=0 zero_frames=0
//
// calls: output calls in the window. late: calls whose gap from the previous call is longer than
// LateGapNs. max_gap_ms: the longest such gap. empty: calls made while the queue held no buffer.
// zero_frames: frames sent with both samples zero. The switch is read once at start and defaults
// off. This header holds the pure window arithmetic so host tests can reach it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <time.h>

namespace Eden::AudioWindow {

inline constexpr const char* kSwitch = "EDEN_AUDIO_WINDOW";
inline constexpr std::uint64_t kWindowNs = 5'000'000'000;

// Exact "1" turns the switch on; unset or any other value leaves it off.
inline bool SwitchEnabled(const char* value) noexcept {
    return value != nullptr && std::string_view{value} == "1";
}

// One and a half grains: the gap that makes a call late.
inline constexpr std::uint64_t LateGapNs(std::uint64_t grain_frames, std::uint64_t rate) noexcept {
    return grain_frames * 1'500'000'000 / rate;
}

inline std::uint64_t MonotonicNs() noexcept {
    timespec value{};
    clock_gettime(CLOCK_MONOTONIC, &value);
    return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(value.tv_nsec);
}

struct Window {
    std::uint64_t start_ns = 0;
    std::uint64_t last_call_ns = 0;
    std::uint64_t calls = 0;
    std::uint64_t late = 0;
    std::uint64_t max_gap_ns = 0;
    std::uint64_t empty = 0;
    std::uint64_t zero_frames = 0;
};

inline Window Open(std::uint64_t now_ns) noexcept {
    return Window{now_ns, now_ns};
}

inline void Record(Window& window, std::uint64_t now_ns, bool queue_empty,
                   std::uint64_t zero_frames, std::uint64_t late_gap_ns) noexcept {
    const std::uint64_t gap = now_ns - window.last_call_ns;
    ++window.calls;
    if (gap > late_gap_ns)
        ++window.late;
    if (gap > window.max_gap_ns)
        window.max_gap_ns = gap;
    window.empty += queue_empty ? 1 : 0;
    window.zero_frames += zero_frames;
    window.last_call_ns = now_ns;
}

inline bool Due(const Window& window, std::uint64_t now_ns) noexcept {
    return now_ns - window.start_ns >= kWindowNs;
}

// The next window keeps the last call's time, so its first gap spans the boundary.
inline Window Next(const Window& window, std::uint64_t now_ns) noexcept {
    return Window{now_ns, window.last_call_ns};
}

// Writes the window's line, ending in a newline. Returns the length, or a negative value on error.
inline int Format(char* buffer, std::size_t size, const Window& window,
                  std::uint64_t now_ns) noexcept {
    return std::snprintf(
        buffer, size,
        "EDEN_AUDIO_WINDOW window_ms=%.0f calls=%llu late=%llu max_gap_ms=%.2f empty=%llu "
        "zero_frames=%llu\n",
        static_cast<double>(now_ns - window.start_ns) / 1e6,
        static_cast<unsigned long long>(window.calls), static_cast<unsigned long long>(window.late),
        static_cast<double>(window.max_gap_ns) / 1e6, static_cast<unsigned long long>(window.empty),
        static_cast<unsigned long long>(window.zero_frames));
}

} // namespace Eden::AudioWindow
