// Eden PS5 port: a guest tick counter that gives when a frame is a little late.
//
// Some games time their own frames with the system tick counter and choose their frame rate by
// it: a large open-world game shows a frame every two display refreshes while its frames take
// 33.3 ms, and goes to three refreshes (20 frames a second) after a few frames that took longer.
// On the console its heavy scenes need 34 to 37 ms a frame: a few percent over, for which the
// game gave up a third of its frame rate, tried again a second later, and gave up again.
//
// The counter the guest reads follows the clock at a rate of its own (Scale). While the game
// hands its frames in on time the rate is 1. When frames come later than the interval the game
// asked for, the rate is lowered, by up to 15%, so that the game times them at just under that
// interval: it keeps its frame rate, and the frames are shown as they come (27 to 28 a second
// in those scenes instead of 20 to 22). Frames later than that read late even so, and the game
// goes down a step as it would on its own. Only what the guest reads from the counter
// stretches; the kernel's timeouts, the display and the audio keep the clock.
// (Backported from ProsperoEden; EDEN_GUEST_CLOCK=0 or dev-settings guest_clock=off keeps the
// rate at 1. A set EDEN_GUEST_CLOCK wins over dev-settings.)
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "common/cpu_features.h"
#include "env_file.h"

namespace Eden::GuestClock {
inline constexpr std::uint32_t kOne = 1u << 16;                  // rates are 16.16
inline constexpr std::uint32_t kLowest = (kOne * 85 + 50) / 100; // 15% is the most it gives
inline std::atomic<std::uint32_t> sequence{0};                   // odd while the three below change
inline std::atomic<std::uint64_t> host_base{0}, guest_base{0};
inline std::atomic<std::uint32_t> rate{kOne};
inline std::atomic_flag writing = ATOMIC_FLAG_INIT;
// dev-settings guest_clock=off or EDEN_GUEST_CLOCK=0: the counter follows the clock (rate 1)
// whatever the frames do.
inline std::atomic<bool> enabled{true};
// EDEN_GUEST_CLOCK_RECOVER: a period that reads on time in guest time raises the rate again.
inline std::atomic<bool> recover{false};
// EDEN_GUEST_CLOCK_LOG: one stderr line for each rate change.
inline std::atomic<bool> log_changes{false};

// The pacing window and the on-time frames counted for a recovery step. One thread calls
// FrameQueued; ResetForSession clears them when a session starts.
inline std::uint64_t last_ns = 0, fast_seen_ns = 0;
inline int last_interval = 0, fast_interval = 0;
inline std::array<std::uint64_t, 4> periods{};
inline unsigned filled = 0, at = 0;
inline unsigned on_time_frames = 0;

// A new session starts with no measured periods and no recovery steps counted.
inline void ResetForSession() noexcept {
    last_ns = fast_seen_ns = 0;
    last_interval = fast_interval = 0;
    periods.fill(0);
    filled = at = 0;
    on_time_frames = 0;
}

// Reads the guest clock's switches at each game launch; a game's own switch file sets them too.
// An unset or empty EDEN_GUEST_CLOCK uses enabled_when_unset (false when dev-settings
// guest_clock=off); "0" and "off" turn the counter off. The other two use Truthy, as every
// EDEN_* switch does.
inline void ReadSwitches(bool enabled_when_unset = true) noexcept {
    const char* const clock_value = std::getenv("EDEN_GUEST_CLOCK");
    if (clock_value != nullptr && clock_value[0] != '\0') {
        const bool off = std::strcmp(clock_value, "0") == 0 || std::strcmp(clock_value, "off") == 0;
        enabled.store(!off, std::memory_order_relaxed);
    } else {
        enabled.store(enabled_when_unset, std::memory_order_relaxed);
    }
    recover.store(Eden::EnvFile::Truthy(std::getenv("EDEN_GUEST_CLOCK_RECOVER")),
                  std::memory_order_relaxed);
    log_changes.store(Eden::EnvFile::Truthy(std::getenv("EDEN_GUEST_CLOCK_LOG")),
                      std::memory_order_relaxed);
}

// The guest's reading for a reading of the clock's counter.
inline std::uint64_t Scale(std::uint64_t host) noexcept {
    for (;;) {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        const std::uint64_t from = host_base.load(std::memory_order_relaxed);
        const std::uint64_t base = guest_base.load(std::memory_order_relaxed);
        const std::uint32_t now = rate.load(std::memory_order_relaxed);
        if ((before & 1) || sequence.load(std::memory_order_acquire) != before) continue;
        // A reading taken just before the rate changed: the counter never goes back.
        return host <= from ? base : base + (((host - from) * now) >> 16);
    }
}

// The counter goes on from where it is, at a new rate. period_ns and target_ns are the window's
// worst period and the target, for the optional log line.
inline void SetRate(std::uint32_t next, std::uint64_t period_ns, std::uint64_t target_ns) noexcept {
    while (writing.test_and_set(std::memory_order_acquire)) {}
    const std::uint32_t current = rate.load(std::memory_order_relaxed);
    const bool changed = current != next;
    if (changed) {
        const std::uint64_t host = static_cast<std::uint64_t>(Common::g_wall_clock.GetCNTPCT());
        const std::uint64_t guest = Scale(host);
        sequence.fetch_add(1, std::memory_order_acq_rel);
        host_base.store(host, std::memory_order_relaxed);
        guest_base.store(guest, std::memory_order_relaxed);
        rate.store(next, std::memory_order_relaxed);
        sequence.fetch_add(1, std::memory_order_acq_rel);
    }
    writing.clear(std::memory_order_release);
    if (changed && log_changes.load(std::memory_order_relaxed)) {
        const std::uint64_t t_ms =
            static_cast<std::uint64_t>(Common::g_wall_clock.GetTimeNS().count()) / 1'000'000;
        std::fprintf(stderr, "EDEN_GUEST_CLOCK t_ms=%llu period_ns=%llu target_ns=%llu rate_from=%u rate_to=%u\n",
                     static_cast<unsigned long long>(t_ms),
                     static_cast<unsigned long long>(period_ns),
                     static_cast<unsigned long long>(target_ns), current, next);
    }
}

// The rate for frames that came `period_ns` apart when the game asked for `target_ns`: 1 on
// time, otherwise the share that makes the period read 2% under the target, and no lower than
// the most the counter gives.
constexpr std::uint32_t RateFor(std::uint64_t period_ns, std::uint64_t target_ns) noexcept {
    if (target_ns == 0 || period_ns * 1000 <= target_ns * 1003) return kOne;
    const std::uint64_t wanted = target_ns * 98 / 100 * kOne / period_ns;
    return wanted < kLowest ? kLowest : static_cast<std::uint32_t>(wanted);
}

// The rate after a window whose worst period is `period_ns` for `target_ns`. With `recover` off
// it is RateFor as before. With it on, a period that reads on time in guest time raises the rate
// one step kOne / 100 toward kOne; a late period lowers it as RateFor does.
constexpr std::uint32_t RateAfter(std::uint64_t period_ns, std::uint64_t target_ns,
                                  std::uint32_t current_rate, bool recover) noexcept {
    if (target_ns == 0) return kOne;
    if (!recover) return RateFor(period_ns, target_ns);
    const std::uint64_t guest_period_ns = (period_ns * current_rate) >> 16;
    if (guest_period_ns > target_ns * 1003 / 1000) return RateFor(period_ns, target_ns);
    if (current_rate >= kOne) return kOne;
    // One step is at most kOne / 100; the last step only fills what is left to kOne.
    const std::uint32_t next = current_rate + kOne / 100;
    return next >= kOne ? kOne : next;
}

// The game hands a frame in (BufferQueueProducer::QueueBuffer), asking for it to be shown
// `swap_interval` refreshes of the guest's 60 Hz display after the last. One thread calls this.
//
// While the game shows frames at the fastest interval it has used lately, the rate follows how
// late they come. When it has just gone down a step (a longer interval than three seconds ago),
// the counter gives all it can: timed honestly there, the game would wait for frames that take
// less than the shorter interval before it comes back up, and stay down in scenes that need a
// few percent more. When it comes back up the rate stays as it is until four frames tell.
inline void FrameQueued(int swap_interval) noexcept {
    const std::uint64_t now_ns = static_cast<std::uint64_t>(Common::g_wall_clock.GetTimeNS().count());
    const std::uint64_t period = now_ns - last_ns;
    last_ns = now_ns;
    if (!enabled.load(std::memory_order_relaxed) || swap_interval < 1 || swap_interval > 4) {
        SetRate(kOne, period, 0);
        return;
    }
    const std::uint64_t target = static_cast<std::uint64_t>(swap_interval) * 16'666'667;
    if (fast_interval == 0 || swap_interval <= fast_interval || now_ns - fast_seen_ns > 3'000'000'000ull) {
        fast_interval = swap_interval;
        fast_seen_ns = now_ns;
    }
    if (swap_interval != last_interval) {
        last_interval = swap_interval;
        filled = at = 0;
        on_time_frames = 0;
    }
    // A title that shows a frame every refresh and comes a little late keeps an honest clock.
    // Its audio is produced in guest time while the sink paces it in real time, so a stretched
    // counter makes the guest produce fewer samples than the sink plays: the ring underruns and
    // the audio clicks, and the picture drifts away from the sound, while the game believes it
    // is on time. The give is for the two-refresh step, where a few percent decides 30 against
    // 20; at one refresh the game can drop a step itself and stay in sync.
    if (swap_interval == 1) {
        on_time_frames = 0;
        SetRate(kOne, period, target);
        return;
    }
    if (swap_interval > fast_interval) {
        on_time_frames = 0;
        SetRate(kLowest, period, target);
        return;
    }
    // A hitch (loading, a shader being built) is not what the game's frames take: it is left out.
    if (period > target * 16 / 10) return;
    periods[at] = period;
    at = (at + 1) % periods.size();
    filled = (std::min)(filled + 1, static_cast<unsigned>(periods.size()));
    const std::uint32_t current = rate.load(std::memory_order_relaxed);
    if (filled < periods.size() && current != kOne) return;
    const std::uint64_t worst = *std::max_element(periods.begin(), periods.begin() + filled);
    const bool recovery = recover.load(std::memory_order_relaxed);
    if (recovery) {
        const std::uint64_t guest_period_ns = (worst * current) >> 16;
        if (target != 0 && guest_period_ns <= target * 1003 / 1000) {
            // On time in guest time: one step up every four such frames.
            if (current != kOne) {
                if (++on_time_frames < 4) return;
                on_time_frames = 0;
            }
        } else {
            // A late period lowers the rate as before and restarts the count.
            on_time_frames = 0;
        }
    }
    const std::uint32_t next = RateAfter(worst, target, current, recovery);
    // Small changes are not worth a new base for every reader.
    if (next == kOne ? current != kOne : (next > current ? next - current : current - next) > kOne / 400)
        SetRate(next, worst, target);
}
} // namespace Eden::GuestClock
