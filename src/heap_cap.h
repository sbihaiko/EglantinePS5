// SPDX-License-Identifier: GPL-3.0-or-later
// ---- EDEN_HEAP_CAP_MB: a fault-injection ceiling on the pool budget the heap grows from ----
//
// Issue #19, AC 3: the recovery path of a failed heap allocation runs only when a real area load
// empties the pool, which took 25 minutes of play on 2026-12-08. The switch makes that state in
// minutes. It is read once at start (headless/main.cpp) and one EDEN_HEAP_CAP line names the
// value. Unset, or 0: off, and the growth path takes no cap decision and writes no line.
//
// The cap models a full pool, not a broken allocator. The heap and the guest's memory take from
// the same pool, so the cap is spent by both: the heap's committed range (src/memory_pages.cpp,
// CommitMemoryRangeFrom and its give-backs) and the guest's committed memory (guest_committed).
// A take that would pass the cap is refused like a pool that has no room. The new-handler then
// asks the guest memory service for memory; the service pages guest memory out, its committed
// bytes go down, and the retry fits. A cap on the heap's own bytes alone could never be
// satisfied by that recovery, and the recovery would end the session instead of proving it.
//
// The count of the heap's committed range is kept whether the switch is set or not: the C++
// runtime may grow the heap before main reads the switch, and a cap must know what the heap took
// before it. A growth and a give-back therefore keep the count; the cap itself is one relaxed load
// and a comparison, which a 0 cap (the switch unset) passes, so no take is refused and no line is
// written.
#pragma once

#include <atomic>
#include <cstddef>

namespace Eden::HeapCap {

struct State {
    std::atomic<std::size_t> bytes{0}; // the cap in bytes; 0: off
    std::atomic<std::size_t> held{0};  // bytes the heap's committed range holds
    std::atomic<bool> read{false};     // the switch was read (once)
};

// The one state of the process: the heap's growth updates it (src/memory_pages.cpp), the app
// reads the switch into it at start, and the host check drives it through the same calls.
inline State& Global() noexcept {
    static State state;
    return state;
}

// A MiB count, digits only. Anything else, and 0 itself, is off (the value an unset switch has).
inline std::size_t ParseMiB(const char* text) noexcept {
    constexpr std::size_t MostMiB = std::size_t{1} << 20; // 1 TiB: above any console's pool
    if (text == nullptr || *text == '\0') return 0;
    std::size_t mib = 0;
    for (const char* at = text; *at != '\0'; ++at) {
        if (*at < '0' || *at > '9') return 0;
        mib = mib * 10 + static_cast<std::size_t>(*at - '0');
        if (mib > MostMiB) return 0;
    }
    return mib;
}

// Reads the switch once. The first call wins; later calls return what it stored.
inline std::size_t ReadOnce(const char* text) noexcept {
    State& state = Global();
    if (!state.read.load(std::memory_order_acquire)) {
        const std::size_t mib = ParseMiB(text);
        state.bytes.store(mib << 20, std::memory_order_release);
        state.read.store(true, std::memory_order_release);
    }
    return state.bytes.load(std::memory_order_acquire);
}

// Whether a take of `bytes` fits the budget: the heap's committed range plus the guest's
// committed memory may not pass the cap. `cap` 0: off.
inline bool Fits(std::size_t cap, std::size_t heap_held, std::size_t guest_held,
                 std::size_t bytes) noexcept {
    if (cap == 0) return true;
    if (heap_held > cap || guest_held > cap - heap_held) return false;
    return bytes <= cap - heap_held - guest_held;
}

inline void Add(std::size_t bytes) noexcept {
    Global().held.fetch_add(bytes, std::memory_order_relaxed);
}

// Saturating: a give-back never takes the count below zero, whatever went wrong around it.
inline void Subtract(std::size_t bytes) noexcept {
    std::atomic<std::size_t>& held = Global().held;
    std::size_t value = held.load(std::memory_order_relaxed);
    while (value >= bytes &&
           !held.compare_exchange_weak(value, value - bytes, std::memory_order_relaxed)) {
    }
}

} // namespace Eden::HeapCap

extern "C" {
// src/memory_pages.cpp: read EDEN_HEAP_CAP_MB once and write the EDEN_HEAP_CAP line when set.
void eden_heap_cap_start() noexcept;
// The cap in bytes; 0 when the switch is unset, refused, or off.
std::size_t eden_heap_cap_bytes() noexcept;
}
