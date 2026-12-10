// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

// SPEC 29 follow-up (#46): Lichii's #3166 fast-path ports, the MKW frame pacing, and the three
// performance patches that follow Phase 14. Each patch is one logical group and carries one
// switch, off by default, so a regression names its patch and turns it off from nx2_switches.txt
// or env.txt:
// - EDEN_NX2_PORT_3166_COMMON=1: the common and core half of #3166 (core_pinning, the fs read
//   helpers, the range sets, the spin lock, core timing, the device memory manager's protection
//   bridging, the kernel scheduler and idle path, and the software-matrix shader change).
// - EDEN_NX2_PORT_3166_VIDEO=1: the video half of #3166 (the GpuSplit zero-drain sync, the inline
//   Turing macro JIT, Kind::AddInstances, and the DMA pusher fast paths).
// - EDEN_NX2_PORT_3166_CACHE=1: the buffer, texture and Vulkan half of #3166 (UBO reuse,
//   UsageTracker, QueryCache, the scheduler and the texture cache fast paths).
// - EDEN_NX2_PORT_MKW_PACING=1: Mario Kart World's frames_ahead=1, the async composite, the split
//   TickFrame, and the ArenaClock isolation.
// - EDEN_NX2_PORT_BACKLOOP=1: the inlined GpuSplit back-loop fast kinds, the 128-entry
//   clean-invalidation table, and the UnlentDraw that does not spill to the heap.
// - EDEN_NX2_PORT_TLB128=1: the 128-entry big-page TLB, the cached fast-draw parameter mask, the
//   aligned frame delta, and the inline UBO mismatch check.
// - EDEN_NX2_PORT_MEMSHARE=1: the MemoryManager without false sharing, the 4 KiB small-page TLB,
//   and the inline SSE2 uniform and constant-buffer copies.
namespace VideoCore::PortSwitches {

inline std::atomic<bool> g_3166_common{false};
inline std::atomic<bool> g_3166_video{false};
inline std::atomic<bool> g_3166_cache{false};
inline std::atomic<bool> g_mkw_pacing{false};
inline std::atomic<bool> g_backloop{false};
inline std::atomic<bool> g_tlb128{false};
inline std::atomic<bool> g_memshare{false};

[[nodiscard]] inline bool Parse(const char* name) noexcept {
    const char* const value = std::getenv(name);
    return value != nullptr && value[0] == '1';
}

/// Called by VideoCore::CreateGPU next to ReadSwitch. The frontend's LoadNx2Switches runs before
/// it and puts every nx2_switches.txt entry into the environment
/// (Eglantine/src/lichii/nx2_switches.h), so a switch set there takes effect from that point on.
inline void ReadFastPathSwitches() {
    g_3166_common.store(Parse("EDEN_NX2_PORT_3166_COMMON"), std::memory_order_relaxed);
    g_3166_video.store(Parse("EDEN_NX2_PORT_3166_VIDEO"), std::memory_order_relaxed);
    g_3166_cache.store(Parse("EDEN_NX2_PORT_3166_CACHE"), std::memory_order_relaxed);
    g_mkw_pacing.store(Parse("EDEN_NX2_PORT_MKW_PACING"), std::memory_order_relaxed);
    g_backloop.store(Parse("EDEN_NX2_PORT_BACKLOOP"), std::memory_order_relaxed);
    g_tlb128.store(Parse("EDEN_NX2_PORT_TLB128"), std::memory_order_relaxed);
    g_memshare.store(Parse("EDEN_NX2_PORT_MEMSHARE"), std::memory_order_relaxed);
}

[[nodiscard]] inline bool Port3166Common() noexcept {
    return g_3166_common.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Port3166Video() noexcept {
    return g_3166_video.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Port3166Cache() noexcept {
    return g_3166_cache.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool MkwPacing() noexcept {
    return g_mkw_pacing.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool BackLoop() noexcept {
    return g_backloop.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Tlb128() noexcept {
    return g_tlb128.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool MemShare() noexcept {
    return g_memshare.load(std::memory_order_relaxed);
}

} // namespace VideoCore::PortSwitches
