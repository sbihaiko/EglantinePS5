// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/engines/maxwell_dma.h"
#include "video_core/nx2_port_switches.h"

using Tegra::DMA::RemapKind;
using Tegra::Engines::MaxwellDMA;
using Remap = MaxwellDMA::RemapConst;
using Swizzle = Remap::Swizzle;
using Launch = MaxwellDMA::LaunchDMA;

namespace {
constexpr std::size_t LaunchDma = 0x300 / sizeof(u32);
constexpr std::size_t OffsetOutLower = 0x40C / sizeof(u32);
constexpr std::size_t PitchOut = 0x414 / sizeof(u32);
constexpr std::size_t LineLengthIn = 0x418 / sizeof(u32);
constexpr std::size_t LineCount = 0x41C / sizeof(u32);
constexpr std::size_t RemapConstWord = 0x700 / sizeof(u32);

Remap MakeRemap(Swizzle x, Swizzle y, Swizzle z, Swizzle w) {
    Remap remap{};
    remap.component_size_minus_one.Assign(0);
    remap.num_src_components_minus_one.Assign(3);
    remap.num_dst_components_minus_one.Assign(3);
    remap.dst_x.Assign(x);
    remap.dst_y.Assign(y);
    remap.dst_z.Assign(z);
    remap.dst_w.Assign(w);
    return remap;
}

// The packed word of the compute pass (vulkan_depth_stencil_pack.comp): stencil_low gives S8D24.
u32 GpuPackedWord(u32 depth, u32 stencil, bool stencil_low) {
    return stencil_low ? ((depth << 8) | stencil) : (depth | (stencil << 24));
}

std::span<u8> AsBytes(std::vector<u32>& words) {
    return {reinterpret_cast<u8*>(words.data()), words.size() * sizeof(u32)};
}
} // namespace

TEST_CASE("MaxwellDMA byte rotation classifies the D24S8 and S8D24 component swaps",
          "[video_core][maxwell_dma]") {
    CHECK(MaxwellDMA::RotationOf(MakeRemap(Swizzle::SRC_W, Swizzle::SRC_X, Swizzle::SRC_Y,
                                           Swizzle::SRC_Z)) == RemapKind::RotateRight1);
    CHECK(MaxwellDMA::RotationOf(MakeRemap(Swizzle::SRC_Y, Swizzle::SRC_Z, Swizzle::SRC_W,
                                           Swizzle::SRC_X)) == RemapKind::RotateLeft1);
    CHECK_FALSE(MaxwellDMA::RotationOf(MakeRemap(Swizzle::SRC_X, Swizzle::SRC_Y, Swizzle::SRC_Z,
                                                 Swizzle::SRC_W))
                    .has_value());
    CHECK_FALSE(MaxwellDMA::RotationOf(MakeRemap(Swizzle::SRC_Z, Swizzle::SRC_Y, Swizzle::SRC_X,
                                                 Swizzle::SRC_W))
                    .has_value());
}

TEST_CASE("MaxwellDMA byte rotation CPU fallback matches the GPU pack for both rotations",
          "[video_core][maxwell_dma]") {
    // Worked example: the D24S8 word 0xAB123456 holds depth 0x123456 and stencil 0xAB.
    std::vector<u32> right_example{0xAB123456U};
    MaxwellDMA::ApplyRotationRows(AsBytes(right_example), 1, 1, 4, RemapKind::RotateRight1);
    CHECK(right_example[0] == 0x123456ABU);

    std::vector<u32> left_example{0x123456ABU};
    MaxwellDMA::ApplyRotationRows(AsBytes(left_example), 1, 1, 4, RemapKind::RotateLeft1);
    CHECK(left_example[0] == 0xAB123456U);

    constexpr u32 count = 256;
    std::vector<u32> d24s8(count);
    std::vector<u32> s8d24(count);
    std::vector<u32> gpu_right(count);
    std::vector<u32> gpu_left(count);
    for (u32 i = 0; i < count; ++i) {
        const u32 depth = (i * 0x10203U + 0x5U) & 0xffffffU;
        const u32 stencil = (i * 37U + 11U) & 0xffU;
        d24s8[i] = depth | (stencil << 24);
        s8d24[i] = (depth << 8) | stencil;
        gpu_right[i] = GpuPackedWord(depth, stencil, true);
        gpu_left[i] = GpuPackedWord(depth, stencil, false);
    }

    MaxwellDMA::ApplyRotationRows(AsBytes(d24s8), count, 1, count * 4, RemapKind::RotateRight1);
    CHECK(d24s8 == gpu_right);

    MaxwellDMA::ApplyRotationRows(AsBytes(s8d24), count, 1, count * 4, RemapKind::RotateLeft1);
    CHECK(s8d24 == gpu_left);
}

TEST_CASE("MaxwellDMA byte rotation is off unless EDEN_NX2_PORT_DMA_BYTE_ROTATE is set",
          "[video_core][maxwell_dma]") {
    std::array<u32, MaxwellDMA::RegisterCount> regs{};
    Launch launch{};
    launch.multi_line_enable.Assign(1);
    launch.remap_enable.Assign(1);
    launch.src_memory_layout.Assign(Launch::MemoryLayout::BLOCKLINEAR);
    launch.dst_memory_layout.Assign(Launch::MemoryLayout::PITCH);
    regs[LaunchDma] = std::bit_cast<u32>(launch);
    regs[OffsetOutLower] = 0x1000;
    regs[PitchOut] = 16;
    regs[LineLengthIn] = 16;
    regs[LineCount] = 2;
    const Remap rotation = MakeRemap(Swizzle::SRC_W, Swizzle::SRC_X, Swizzle::SRC_Y, Swizzle::SRC_Z);
    std::memcpy(&regs[RemapConstWord], &rotation, sizeof(rotation));

    VideoCore::PortSwitches::g_dma_byte_rotate.store(false, std::memory_order_relaxed);
    const auto off = MaxwellDMA::WritesOfLaunch(regs);
    CHECK(off.destination.size == 32);

    VideoCore::PortSwitches::g_dma_byte_rotate.store(true, std::memory_order_relaxed);
    const auto on = MaxwellDMA::WritesOfLaunch(regs);
    CHECK(on.destination.size == 128);

    VideoCore::PortSwitches::g_dma_byte_rotate.store(false, std::memory_order_relaxed);
}

TEST_CASE("MaxwellDMA CPU fallback rotates D24S8/S8D24 rows and preserves padding",
          "[video_core][maxwell_dma]") {
    // Two 4-byte pixels per row and a 16-byte pitch: 8 bytes of padding end each row.
    constexpr u32 width_pixels = 2;
    constexpr u32 pitch = 16;
    constexpr u32 height = 3;
    constexpr u32 padding_word = 0xCCCCCCCCU;
    std::vector<u32> dst(pitch * height / sizeof(u32), padding_word);
    for (u32 y = 0; y < height; ++y) {
        dst[y * 4 + 0] = 0xAB123456U;
        dst[y * 4 + 1] = 0xCD654321U;
    }

    // A 3-line copy from origin_y 1 of a 3-row source writes 2 rows, which start at row 0.
    CHECK(MaxwellDMA::CpuRotatedRows(3, height, 1) == 2);
    CHECK(MaxwellDMA::CpuRotatedRows(2, height, 0) == 2);
    CHECK(MaxwellDMA::CpuRotatedRows(4, height, 3) == 0);
    CHECK(MaxwellDMA::CpuRotatedRows(4, height, 5) == 0);

    MaxwellDMA::ApplyRotationRows(AsBytes(dst), width_pixels, 2, pitch, RemapKind::RotateRight1);
    CHECK(dst[0] == 0x123456ABU);
    CHECK(dst[1] == 0x654321CDU);
    CHECK(dst[4] == 0x123456ABU);
    CHECK(dst[5] == 0x654321CDU);
    CHECK(dst[8] == 0xAB123456U);
    CHECK(dst[9] == 0xCD654321U);
    for (u32 y = 0; y < height; ++y) {
        CHECK(dst[y * 4 + 2] == padding_word);
        CHECK(dst[y * 4 + 3] == padding_word);
    }
}
