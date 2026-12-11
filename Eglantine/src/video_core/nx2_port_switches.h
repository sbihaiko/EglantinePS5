// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

// SPEC 29 follow-up: Lichii's Phase 9 to 14 port (zortos293/Lichii nx2 26c26cb49b, 86d2f62624,
// c96f32983a, and the Phase 12 to 14 commits). Each phase is one logical patch group and carries
// one switch, off by default, so a regression names its phase and turns it off from env.txt:
// - EDEN_NX2_PORT_PHASE9=1: in-place unlent ring emplacement, constant-buffer page cache, clean
//   invalidation cache, GPU-written generation, upload and indirect-reset fast paths.
// - EDEN_NX2_PORT_PHASE10=1: GPUBack hot path, zero-init emplacement, owed-word filter, read
//   download fence skip, and the wider clean invalidation cache.
// - EDEN_NX2_PORT_PHASE11=1: unlent FlushRegionForRead and early downloads, dynamic-aware
//   pipeline key mask, tracked engine writes, and the dirty vertex-buffer scan.
// - EDEN_NX2_PORT_PHASE12=1: deferred render flush, the render image cache, the constant-buffer
//   and uniform binding skips, the queued early host read, and the host descriptor page cache.
// - EDEN_NX2_PORT_PHASE13=1: the write-combined uniform stream path, local write dedup, and the
//   buffer LRU tick.
// - EDEN_NX2_PORT_PHASE14=1: the deeper follower ring and the 16-page clean-invalidation
//   generation cache.
namespace VideoCore::PortSwitches {

inline std::atomic<bool> g_phase9{false};
inline std::atomic<bool> g_phase10{false};
inline std::atomic<bool> g_phase11{false};
inline std::atomic<bool> g_phase12{false};
inline std::atomic<bool> g_phase13{false};
inline std::atomic<bool> g_phase14{false};

[[nodiscard]] inline bool Parse(const char* name) noexcept {
    const char* const value = std::getenv(name);
    return value != nullptr && value[0] == '1';
}

/// Called by VideoCore::CreateGPU. The frontend's LoadNx2Switches runs before it and puts every
/// nx2_switches.txt entry into the environment (Eglantine/src/lichii/nx2_switches.h), so a switch
/// set there takes effect from that point on.
inline void ReadSwitch() {
    g_phase9.store(Parse("EDEN_NX2_PORT_PHASE9"), std::memory_order_relaxed);
    g_phase10.store(Parse("EDEN_NX2_PORT_PHASE10"), std::memory_order_relaxed);
    g_phase11.store(Parse("EDEN_NX2_PORT_PHASE11"), std::memory_order_relaxed);
    g_phase12.store(Parse("EDEN_NX2_PORT_PHASE12"), std::memory_order_relaxed);
    g_phase13.store(Parse("EDEN_NX2_PORT_PHASE13"), std::memory_order_relaxed);
    g_phase14.store(Parse("EDEN_NX2_PORT_PHASE14"), std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase9() noexcept {
    return g_phase9.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase10() noexcept {
    return g_phase10.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase11() noexcept {
    return g_phase11.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase12() noexcept {
    return g_phase12.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase13() noexcept {
    return g_phase13.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase14() noexcept {
    return g_phase14.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PERF_COMMON=1: the performance-common paths, read from the environment once.
[[nodiscard]] inline bool PerfCommon() noexcept {
    static const bool enabled = Parse("EDEN_NX2_PORT_PERF_COMMON");
    return enabled;
}

} // namespace VideoCore::PortSwitches
