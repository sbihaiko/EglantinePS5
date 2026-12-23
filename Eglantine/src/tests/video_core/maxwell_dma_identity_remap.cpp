// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstddef>

#include <catch2/catch_test_macros.hpp>

#include "video_core/engines/maxwell_dma.h"
#include "video_core/nx2_port_switches.h"

using Tegra::Engines::MaxwellDMA;

namespace {
constexpr std::size_t LaunchDma = 0x300 / sizeof(u32);
constexpr std::size_t OffsetOutLower = 0x40C / sizeof(u32);
constexpr std::size_t PitchOut = 0x414 / sizeof(u32);
constexpr std::size_t LineLengthIn = 0x418 / sizeof(u32);
constexpr std::size_t LineCount = 0x41C / sizeof(u32);
constexpr std::size_t RemapConst = 0x700 / sizeof(u32);
} // namespace

TEST_CASE("MaxwellDMA identity remap extracts element bytes per pixel safely",
          "[video_core][maxwell_dma]") {
    std::array<u32, MaxwellDMA::RegisterCount> regs{};
    regs[LaunchDma] = (1U << 8) | (1U << 9) | (1U << 10);
    regs[OffsetOutLower] = 0x1000;
    regs[PitchOut] = 16;
    regs[LineLengthIn] = 16;
    regs[LineCount] = 2;
    regs[RemapConst + 2] = 3U << 16;

    VideoCore::PortSwitches::g_dma_identity_remap.store(false, std::memory_order_relaxed);
    const auto off = MaxwellDMA::WritesOfLaunch(regs);
    CHECK(off.destination.size == 32);

    VideoCore::PortSwitches::g_dma_identity_remap.store(true, std::memory_order_relaxed);
    const auto on = MaxwellDMA::WritesOfLaunch(regs);
    CHECK(on.destination.size == 128);
    CHECK(on.destination.address == 0x1000);
    CHECK(on.destination.size >= 80);

    VideoCore::PortSwitches::g_dma_identity_remap.store(false, std::memory_order_relaxed);
}
