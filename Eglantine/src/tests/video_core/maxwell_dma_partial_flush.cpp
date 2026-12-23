// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "core/device_memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/rasterizer_interface.h"

using Tegra::Engines::MaxwellDMA;

namespace {
constexpr u32 LaunchDma = 0x300 / sizeof(u32);
constexpr u32 OffsetInUpper = 0x400 / sizeof(u32);
constexpr u32 OffsetInLower = 0x404 / sizeof(u32);
constexpr u32 OffsetOutUpper = 0x408 / sizeof(u32);
constexpr u32 OffsetOutLower = 0x40C / sizeof(u32);
constexpr u32 PitchIn = 0x410 / sizeof(u32);
constexpr u32 PitchOut = 0x414 / sizeof(u32);
constexpr u32 LineLengthIn = 0x418 / sizeof(u32);
constexpr u32 LineCount = 0x41C / sizeof(u32);
constexpr u32 RemapConst = 0x700 / sizeof(u32);
constexpr u32 DstWidth = 0x710 / sizeof(u32);
constexpr u32 DstHeight = 0x714 / sizeof(u32);
constexpr u32 DstDepth = 0x718 / sizeof(u32);

class NoAccelerateDma final : public Tegra::Engines::AccelerateDMAInterface {
public:
    bool BufferCopy(GPUVAddr, GPUVAddr, u64) override { return false; }
    bool BufferClear(GPUVAddr, u64, u32) override { return false; }
    bool ImageToBuffer(const Tegra::DMA::ImageCopy&, const Tegra::DMA::ImageOperand&,
                       const Tegra::DMA::BufferOperand&) override {
        return false;
    }
    bool BufferToImage(const Tegra::DMA::ImageCopy&, const Tegra::DMA::BufferOperand&,
                       const Tegra::DMA::ImageOperand&) override {
        return false;
    }
};

class FlushRecorder final : public VideoCore::RasterizerInterface {
public:
    struct Flush {
        DAddr addr;
        u64 size;
    };
    std::vector<Flush> flushes;

    void FlushRegionForReader(DAddr addr, u64 size, VideoCommon::CacheType) override {
        flushes.push_back({addr, size});
    }
    Tegra::Engines::AccelerateDMAInterface& AccessAccelerateDMA() override { return dma; }

    void Draw(bool, u32) override {}
    void DrawTexture() override {}
    void Clear(u32) override {}
    void DispatchCompute() override {}
    void ResetCounter(VideoCommon::QueryType) override {}
    void Query(GPUVAddr, VideoCommon::QueryType, VideoCommon::QueryPropertiesFlags, u32,
               u32) override {}
    void BindGraphicsUniformBuffer(size_t, u32, GPUVAddr, u32) override {}
    void DisableGraphicsUniformBuffer(size_t, u32) override {}
    void SignalFence(std::function<void()>&&) override {}
    void SyncOperation(std::function<void()>&&) override {}
    void SignalSyncPoint(u32) override {}
    void SignalReference() override {}
    void ReleaseFences(bool) override {}
    void FlushAll() override {}
    void FlushRegion(DAddr, u64, VideoCommon::CacheType) override {}
    bool MustFlushRegion(DAddr, u64, VideoCommon::CacheType) override { return false; }
    VideoCore::RasterizerDownloadArea GetFlushArea(DAddr addr, u64 size) override {
        return {addr, addr + size, false};
    }
    void InvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void OnCacheInvalidation(DAddr, u64) override {}
    bool OnCPUWrite(DAddr, u64) override { return false; }
    void InvalidateGPUCache() override {}
    void UnmapMemory(DAddr, u64) override {}
    void ModifyGPUMemory(size_t, GPUVAddr, u64) override {}
    void FlushAndInvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void WaitForIdle() override {}
    void FragmentBarrier() override {}
    void TiledCacheBarrier() override {}
    void FlushCommands() override {}
    void TickFrame() override {}
    void AccelerateInlineToMemory(GPUVAddr, size_t, std::span<const u8>) override {}

private:
    NoAccelerateDma dma;
};
} // namespace

TEST_CASE("MaxwellDMA CopyPitchToBlockLinear partial fallback flushes GPU-modified texels",
          "[video_core][maxwell_dma]") {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31};
    FlushRecorder rasterizer;
    memory.BindRasterizer(&rasterizer);

    constexpr GPUVAddr src_gpu = 0x100000;
    constexpr GPUVAddr dst_gpu = 0x400000;
    constexpr DAddr src_dev = 0x1000;
    constexpr DAddr dst_dev = 0x100000;
    constexpr u64 map_size = 0x20000;
    constexpr u64 dst_bytes = 512;
    memory.Map(src_gpu, src_dev, map_size, Tegra::PTEKind::PITCH, false);
    memory.Map(dst_gpu, dst_dev, map_size, Tegra::PTEKind::PITCH, false);

    MaxwellDMA dma{memory};
    dma.BindRasterizer(&rasterizer);
    const auto write = [&](u32 method, u32 value) {
        dma.CallMethod(system, method, value, false);
    };
    write(OffsetInUpper, 0);
    write(OffsetInLower, static_cast<u32>(src_gpu));
    write(OffsetOutUpper, 0);
    write(OffsetOutLower, static_cast<u32>(dst_gpu));
    write(PitchIn, 64);
    write(PitchOut, 64);
    write(LineLengthIn, 64);
    write(LineCount, 4);
    write(DstWidth, 64);
    write(DstHeight, 8);
    write(DstDepth, 1);

    // Pitch source, block linear destination, multi-line copy. The 8-row destination with
    // 4 copied rows is a partial copy.
    const u32 launch = (1U << 7) | (1U << 9);
    const auto flushes_destination = [&] {
        rasterizer.flushes.clear();
        write(LaunchDma, launch);
        return std::any_of(rasterizer.flushes.begin(), rasterizer.flushes.end(),
                           [&](const FlushRecorder::Flush& flush) {
                               return flush.addr < dst_dev + dst_bytes &&
                                      flush.addr + flush.size > dst_dev;
                           });
    };

    VideoCore::PortSwitches::g_dma_partial_flush.store(false, std::memory_order_relaxed);
    CHECK_FALSE(flushes_destination());

    VideoCore::PortSwitches::g_dma_partial_flush.store(true, std::memory_order_relaxed);
    CHECK(flushes_destination());

    VideoCore::PortSwitches::g_dma_partial_flush.store(false, std::memory_order_relaxed);
}

TEST_CASE("MaxwellDMA WritesOfLaunch sizes a pitch span by the base bytes per pixel",
          "[video_core][maxwell_dma]") {
    std::array<u32, MaxwellDMA::RegisterCount> regs{};
    // Pitch destination, with a four-component remap whose element is one byte and is not an
    // identity, so the base bytes per pixel is four and the element bytes are one.
    regs[LaunchDma] = (1U << 8) | (1U << 9) | (1U << 10);
    regs[PitchOut] = 16;
    regs[LineLengthIn] = 16;
    regs[LineCount] = 2;
    regs[RemapConst + 2] = (3U << 24) | (3U << 20);

    VideoCore::PortSwitches::g_dma_partial_flush.store(false, std::memory_order_relaxed);
    CHECK(MaxwellDMA::WritesOfLaunch(regs).destination.size == 32);

    VideoCore::PortSwitches::g_dma_partial_flush.store(true, std::memory_order_relaxed);
    CHECK(MaxwellDMA::WritesOfLaunch(regs).destination.size == 128);

    VideoCore::PortSwitches::g_dma_partial_flush.store(false, std::memory_order_relaxed);
}
