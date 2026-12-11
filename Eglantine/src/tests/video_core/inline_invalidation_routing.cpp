// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstddef>
#include <functional>
#include <span>
#include <utility>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "core/device_memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/memory_manager.h"
#include "video_core/rasterizer_interface.h"

namespace {

class InvalidationRecorder final : public VideoCore::RasterizerInterface {
public:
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
    bool MustFlushRegion(DAddr, u64, VideoCommon::CacheType) override {
        return false;
    }
    VideoCore::RasterizerDownloadArea GetFlushArea(DAddr addr, u64 size) override {
        return {addr, addr + size, false};
    }
    void InvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void OnCacheInvalidation(DAddr, u64) override {}
    bool OnCPUWrite(DAddr, u64) override {
        return false;
    }
    void InvalidateGPUCache() override {}
    void UnmapMemory(DAddr, u64) override {}
    void ModifyGPUMemory(size_t, GPUVAddr, u64) override {}
    void FlushAndInvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void WaitForIdle() override {}
    void FragmentBarrier() override {}
    void TiledCacheBarrier() override {}
    void FlushCommands() override {}
    void TickFrame() override {}
    Tegra::Engines::AccelerateDMAInterface& AccessAccelerateDMA() override {
        std::terminate();
    }
    void AccelerateInlineToMemory(GPUVAddr, size_t, std::span<const u8>) override {}

    void InnerInvalidation(std::span<const std::pair<DAddr, std::size_t>> sequences) override {
        shader_writes.insert(shader_writes.end(), sequences.begin(), sequences.end());
    }

    void InvalidateInlineData(std::span<const std::pair<DAddr, std::size_t>> sequences) {
        inline_writes.insert(inline_writes.end(), sequences.begin(), sequences.end());
    }

    std::vector<std::pair<DAddr, std::size_t>> shader_writes;
    std::vector<std::pair<DAddr, std::size_t>> inline_writes;
};

} // namespace

TEST_CASE("Deferred inline writes invalidate through the inline path, not the shader path",
          "[memory_manager]") {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    InvalidationRecorder rasterizer;
    Tegra::MemoryManager memory{system, device_memory, 40, 1ULL << 34, 16};
    memory.BindRasterizer(&rasterizer);

    constexpr GPUVAddr gpu = 0x100000;
    constexpr DAddr dev = 0x1000;
    constexpr size_t size = 0x20;
    memory.Map(gpu, dev, 0x1000, Tegra::PTEKind::PITCH, false);

    memory.AccumulateInvalidation(gpu, size);
    memory.FlushCaching();

    CHECK(rasterizer.shader_writes.empty());
    REQUIRE(rasterizer.inline_writes.size() == 1);
    CHECK(rasterizer.inline_writes[0].first == dev);
    CHECK(rasterizer.inline_writes[0].second == size);
}
