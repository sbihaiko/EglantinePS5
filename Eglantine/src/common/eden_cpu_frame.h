// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

// EDEN_CPU_FRAME=1 (env.txt, PS5 only, off by default): about every 5 s one line on stderr says
// how much host CPU each emulator thread used per game frame:
//
//   EDEN_CPU_FRAME window_ms=5380 frames=185 frame_ms=29.08 core0=27.10/25.90/310 ... core5=-
//       gpu=9.80 gpuback=24.30 vkworker=6.10 busiest=core0:93
//
// - coreN=<cpu>/<jit>/<runs>: the host thread of guest core N. <cpu> is the thread's CPU time,
//   <jit> the wall time between the JIT's entry and its return, both in ms per frame; <runs> is
//   the JIT's entries per frame. <jit> above <cpu> is time the thread was off the CPU inside guest
//   code or its callbacks (a page fault that waits, a lock, another thread on the CPU). <cpu>
//   above <jit> is host work outside the JIT (SVCs, services, the scheduler).
// - gpu, gpuback, vkworker: the CPU time of the GPU thread, of the split's back thread and of the
//   Vulkan worker, in ms per frame. The back thread spins before it sleeps; that counts as CPU.
// - busiest: the thread with the largest share of one CPU, in percent. A thread near 100 limits
//   the frame.
// - "-": the thread took no reading in the window (it did not pass its hook), or its clock failed.
//   A guest core whose clock failed prints -1.00 for <cpu>.
// - frames=0: the per-frame values are for the whole window.
//
// The console lets only a thread read its own CPU time, so the reporter asks (a counter) and each
// thread reads its clock when it next passes its hook. A line therefore describes the window that
// ended one report earlier. Wall time is the TSC, scaled with CLOCK_MONOTONIC at each report.
// With the switch off a hook is one test of a flag. Only 64-bit titles' guest cores are hooked,
// and not while EDEN_NX2_GUEST_THREAD_STATS is on (that path has its own counters).

#if defined(__PROSPERO__)

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <time.h>
#include <x86intrin.h>

namespace Eden::CpuFrame {

inline constexpr unsigned GuestCores = 6;
inline constexpr unsigned SlotGpu = 6;
inline constexpr unsigned SlotGpuBack = 7;
inline constexpr unsigned SlotVkWorker = 8;
inline constexpr unsigned Slots = 9;
/// TSC ticks between two reports: 5.4 s at the console's 1.596 GHz.
inline constexpr std::uint64_t ReportTsc = 1ULL << 33;

inline bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_CPU_FRAME");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

struct alignas(64) Slot {
    // Written by the slot's own thread only.
    std::atomic<std::uint64_t> run_tsc{0}; ///< TSC ticks inside the JIT so far
    std::atomic<std::uint64_t> runs{0};    ///< JIT entries so far
    // The thread's reading for `epoch`. The four values are written before `epoch` is.
    std::atomic<std::uint64_t> at_tsc{0};
    std::atomic<std::int64_t> at_cpu_ns{-1};
    std::atomic<std::uint64_t> at_run_tsc{0};
    std::atomic<std::uint64_t> at_runs{0};
    std::atomic<std::uint32_t> epoch{0}; ///< 0: no reading yet
};

/// A report's time: what a window starts and ends at.
struct Mark {
    std::uint64_t tsc = 0;
    std::int64_t mono_ns = 0;
    std::uint64_t frames = 0;
    bool valid = false;
};

/// A slot's reading as the reporter last saw it.
struct Seen {
    std::uint64_t at_tsc = 0;
    std::int64_t cpu_ns = -1;
    std::uint64_t run_tsc = 0;
    std::uint64_t runs = 0;
    bool valid = false;
};

struct State {
    std::array<Slot, Slots> slots{};
    alignas(64) std::atomic<std::uint32_t> epoch{0}; ///< The reading asked for; 0: none yet
    std::atomic<std::uint64_t> next_report_tsc{0};
    alignas(64) std::atomic<std::uint64_t> frames{0};
    alignas(64) std::atomic<bool> reporting{false};
    // The reporter's own, under `reporting`.
    std::array<Seen, Slots> seen{};
    Mark older{}; ///< The report before the last one
    Mark newer{}; ///< The last report
};

inline State g_state{};

inline std::int64_t ClockNs(clockid_t id) noexcept {
    timespec value{};
    if (clock_gettime(id, &value) != 0) {
        return -1;
    }
    return static_cast<std::int64_t>(value.tv_sec) * 1'000'000'000 + value.tv_nsec;
}

/// The report line's bytes. Worst case at a real frame: the prefix (~80) + nine slots (a guest
/// core is " coreN=NNNNN.NN/NNNNN.NN/NNNNNNNNNN", about 35 bytes each) + busiest (~17) < 512. The
/// doubles have no fixed bound, so Append also says when the line is cut.
inline constexpr std::size_t LineSize = 1024;

/// Appends one field to the report line. True when all of it fit; false when the line is full
/// (vsnprintf kept size - 1 bytes) or the format failed, so the caller can name the cut.
[[gnu::format(printf, 4, 5)]] inline bool Append(char* line, std::size_t size, std::size_t& used,
                                                 const char* format, ...) noexcept {
    if (used + 1 >= size) {
        return false;
    }
    va_list arguments;
    va_start(arguments, format);
    const int written = std::vsnprintf(line + used, size - used, format, arguments);
    va_end(arguments);
    if (written < 0) {
        return false;
    }
    const std::size_t room = size - used;
    if (static_cast<std::size_t>(written) < room) {
        used += static_cast<std::size_t>(written);
        return true;
    }
    used = size - 1; // what vsnprintf kept; the rest of the line is cut
    return false;
}

/// The calling thread's reading for the epoch asked for, if it has none yet.
inline void Sample(unsigned index) noexcept {
    Slot& slot = g_state.slots[index];
    const std::uint32_t asked = g_state.epoch.load(std::memory_order_relaxed);
    if (asked == 0 || slot.epoch.load(std::memory_order_relaxed) == asked) {
        return;
    }
    slot.at_cpu_ns.store(ClockNs(CLOCK_THREAD_CPUTIME_ID), std::memory_order_relaxed);
    slot.at_tsc.store(__rdtsc(), std::memory_order_relaxed);
    slot.at_run_tsc.store(slot.run_tsc.load(std::memory_order_relaxed), std::memory_order_relaxed);
    slot.at_runs.store(slot.runs.load(std::memory_order_relaxed), std::memory_order_relaxed);
    slot.epoch.store(asked, std::memory_order_release);
}

/// Prints the window between the two reports before this one and asks for new readings.
inline void Report(std::uint64_t now) noexcept {
    State& state = g_state;
    if (state.reporting.exchange(true, std::memory_order_acquire)) {
        return;
    }
    if (now < state.next_report_tsc.load(std::memory_order_relaxed)) {
        state.reporting.store(false, std::memory_order_release);
        return;
    }
    static constexpr std::array<const char*, Slots> Names{
        "core0", "core1", "core2", "core3", "core4", "core5", "gpu", "gpuback", "vkworker"};
    const std::uint32_t asked = state.epoch.load(std::memory_order_relaxed);
    const Mark& older = state.older;
    const Mark& newer = state.newer;
    const bool window = older.valid && newer.valid && newer.tsc > older.tsc &&
                        newer.mono_ns > older.mono_ns;
    const double window_ns = window ? static_cast<double>(newer.mono_ns - older.mono_ns) : 0.0;
    const double ns_per_tsc = window ? window_ns / static_cast<double>(newer.tsc - older.tsc) : 0.0;
    const std::uint64_t frames = window ? newer.frames - older.frames : 0;
    const double per_frame_ms = window_ns / 1e6 / static_cast<double>(frames != 0 ? frames : 1);
    char line[LineSize];
    std::size_t used = 0;
    bool truncated = false;
    if (window) {
        truncated |= !Append(line, sizeof(line), used,
                             "EDEN_CPU_FRAME window_ms=%.0f frames=%llu frame_ms=%.2f",
                             window_ns / 1e6, static_cast<unsigned long long>(frames),
                             per_frame_ms);
    }
    double busiest_share = -1.0;
    unsigned busiest = Slots;
    for (unsigned index = 0; index < Slots; ++index) {
        Slot& slot = state.slots[index];
        Seen& seen = state.seen[index];
        Seen current{};
        if (asked != 0 && slot.epoch.load(std::memory_order_acquire) == asked) {
            current.at_tsc = slot.at_tsc.load(std::memory_order_relaxed);
            current.cpu_ns = slot.at_cpu_ns.load(std::memory_order_relaxed);
            current.run_tsc = slot.at_run_tsc.load(std::memory_order_relaxed);
            current.runs = slot.at_runs.load(std::memory_order_relaxed);
            current.valid = true;
        }
        const bool reading = window && current.valid && seen.valid && current.at_tsc > seen.at_tsc;
        if (window && !reading) {
            truncated |= !Append(line, sizeof(line), used, " %s=-", Names[index]);
        } else if (reading) {
            const double span_ns = static_cast<double>(current.at_tsc - seen.at_tsc) * ns_per_tsc;
            const bool timed = current.cpu_ns >= 0 && seen.cpu_ns >= 0 && span_ns > 0.0;
            const double cpu_share =
                timed ? static_cast<double>(current.cpu_ns - seen.cpu_ns) / span_ns : -1.0;
            const double cpu_ms = timed ? cpu_share * per_frame_ms : -1.0;
            if (timed && cpu_share > busiest_share) {
                busiest_share = cpu_share;
                busiest = index;
            }
            if (index < GuestCores) {
                const double jit_share = static_cast<double>(current.run_tsc - seen.run_tsc) /
                                         static_cast<double>(current.at_tsc - seen.at_tsc);
                const double scale = window_ns / span_ns / static_cast<double>(frames != 0 ? frames : 1);
                truncated |=
                    !Append(line, sizeof(line), used, " %s=%.2f/%.2f/%.0f", Names[index], cpu_ms,
                            jit_share * per_frame_ms,
                            static_cast<double>(current.runs - seen.runs) * scale);
            } else if (timed) {
                truncated |= !Append(line, sizeof(line), used, " %s=%.2f", Names[index], cpu_ms);
            } else {
                truncated |= !Append(line, sizeof(line), used, " %s=-", Names[index]);
            }
        }
        seen = current;
    }
    if (window) {
        if (busiest < Slots) {
            truncated |= !Append(line, sizeof(line), used, " busiest=%s:%.0f", Names[busiest],
                                 busiest_share * 100.0);
        } else {
            truncated |= !Append(line, sizeof(line), used, " busiest=-");
        }
        if (truncated) {
            // A missing field above is a cut line, not a reading. check-cpu-frame.py ignores this
            // line: its first token is not the report tag.
            std::fprintf(stderr, "EDEN_CPU_FRAME_LINE_TRUNCATED dropped_fields=1\n");
        }
        std::fprintf(stderr, "%s\n", line);
    }
    state.older = state.newer;
    state.newer = Mark{now, ClockNs(CLOCK_MONOTONIC), state.frames.load(std::memory_order_relaxed), true};
    // The readings for the report that follows; 0 means "none asked".
    state.epoch.store(asked + 1 != 0 ? asked + 1 : 1, std::memory_order_relaxed);
    state.next_report_tsc.store(now + ReportTsc, std::memory_order_relaxed);
    state.reporting.store(false, std::memory_order_release);
}

/// A guest core's thread, before the JIT runs: the TSC, or 0 with the switch off.
inline std::uint64_t RunBegin() noexcept {
    return Enabled() ? __rdtsc() : 0;
}

/// The same thread, after the JIT returned.
inline void RunEnd(std::size_t core, std::uint64_t begin) noexcept {
    if (begin == 0 || core >= GuestCores) {
        return;
    }
    const std::uint64_t now = __rdtsc();
    Slot& slot = g_state.slots[core];
    slot.run_tsc.store(slot.run_tsc.load(std::memory_order_relaxed) + (now - begin),
                       std::memory_order_relaxed);
    slot.runs.store(slot.runs.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    Sample(static_cast<unsigned>(core));
    if (now >= g_state.next_report_tsc.load(std::memory_order_relaxed)) {
        Report(now);
    }
}

/// A thread with a slot of its own (SlotGpu, SlotGpuBack, SlotVkWorker), once per loop.
inline void Tick(unsigned slot) noexcept {
    if (Enabled() && slot < Slots) {
        Sample(slot);
    }
}

/// One game frame was composited.
inline void Present() noexcept {
    if (Enabled()) {
        g_state.frames.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace Eden::CpuFrame

#else

namespace Eden::CpuFrame {

inline constexpr unsigned SlotGpu = 6;
inline constexpr unsigned SlotGpuBack = 7;
inline constexpr unsigned SlotVkWorker = 8;

constexpr std::uint64_t RunBegin() noexcept {
    return 0;
}
constexpr void RunEnd(std::size_t, std::uint64_t) noexcept {}
constexpr void Tick(unsigned) noexcept {}
constexpr void Present() noexcept {}

} // namespace Eden::CpuFrame

#endif // __PROSPERO__
