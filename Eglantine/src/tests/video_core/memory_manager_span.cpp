// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "src/guest_memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/rasterizer_interface.h"

namespace {

class NullRasterizer final : public VideoCore::RasterizerInterface {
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
};

} // namespace

TEST_CASE("GpuToCpuSpan steps through big and small mapped pages", "[video_core][memory_manager][span]") {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    constexpr u64 big_page_bits = 16;
    constexpr u64 big_page = 1ULL << big_page_bits;
    constexpr u64 small_page = 0x1000;
    constexpr GPUVAddr window = 0x4000'0000;
    constexpr DAddr dev = 0x1000'0000;
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, big_page_bits};
    memory.BindRasterizer(&rasterizer);

    // One big-page mapping followed by small-page mappings whose device addresses are contiguous
    // with the big page.
    memory.Map(window, dev, 2 * big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(window + 2 * big_page, dev + 2 * big_page, 3 * small_page,
               Tegra::PTEKind::PITCH, false);

    {
        const auto [device, step] = memory.GpuToCpuSpan(window + 0x20, 0x20000);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + 0x20);
        REQUIRE(step == big_page - 0x20);
    }
    {
        const auto [device, step] = memory.GpuToCpuSpan(window + 0x20, 0x100);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + 0x20);
        REQUIRE(step == 0x100);
    }
    {
        const auto [device, step] = memory.GpuToCpuSpan(window + big_page + 8, 0x20000);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + big_page + 8);
        REQUIRE(step == big_page - 8);
    }
    {
        const auto [device, step] = memory.GpuToCpuSpan(window + 2 * big_page + 0x100, 0x20000);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + 2 * big_page + 0x100);
        REQUIRE(step == small_page - 0x100);
    }
    {
        const auto [device, step] =
            memory.GpuToCpuSpan(window + 2 * big_page + 3 * small_page - 0x10, 0x20000);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + 2 * big_page + 3 * small_page - 0x10);
        REQUIRE(step == 0x10);
    }
    // An unmapped page reports no device address but still gives the step to the page boundary.
    {
        const auto [device, step] = memory.GpuToCpuSpan(window + 0x1000'0000 + 0xff0, 0x100);
        REQUIRE_FALSE(device.has_value());
        REQUIRE(step == 0x10);
    }
    {
        const auto [device, step] = memory.GpuToCpuSpan(1ULL << 32, 0x100);
        REQUIRE_FALSE(device.has_value());
        REQUIRE(step == 0x100);
    }
    {
        const auto [device, step] = memory.GpuToCpuSpan(window, 0);
        REQUIRE_FALSE(device.has_value());
        REQUIRE(step == 0);
    }
    // A remap changes the serial, so the cached translation is not reused.
    memory.Map(window, dev + 0x1000, 2 * big_page, Tegra::PTEKind::PITCH, true);
    {
        const auto [device, step] = memory.GpuToCpuSpan(window + 0x40, 0x20000);
        REQUIRE(device.has_value());
        REQUIRE(*device == dev + 0x1040);
        REQUIRE(step == big_page - 0x40);
    }
}

TEST_CASE("Large Fibonacci page TLB keeps translations correct behind EDEN_NX2_PORT_MEM_TLB_LARGE",
          "[video_core][memory_manager][tlb]") {
    const char* const previous = std::getenv("EDEN_NX2_PORT_MEM_TLB_LARGE");
    const auto restore_switch = [&] {
        if (previous != nullptr) {
            setenv("EDEN_NX2_PORT_MEM_TLB_LARGE", previous, 1);
        } else {
            unsetenv("EDEN_NX2_PORT_MEM_TLB_LARGE");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };
    SCOPE_EXIT {
        restore_switch();
    };
    unsetenv("EDEN_NX2_PORT_MEM_TLB_LARGE");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::MemTlbLarge());

    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    constexpr u64 big_page_bits = 16;
    constexpr u64 big_page = 1ULL << big_page_bits;
    constexpr u64 small_page = 0x1000;
    constexpr size_t big_count = 300;
    constexpr size_t small_count = 600;
    constexpr GPUVAddr big_window = 0x4000'0000;
    constexpr DAddr big_dev = 0x1000'0000;
    constexpr GPUVAddr small_window = 0x5000'0000;
    constexpr DAddr small_dev = 0x2000'0000;
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, big_page_bits};
    memory.BindRasterizer(&rasterizer);
    memory.Map(big_window, big_dev, big_count * big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(small_window, small_dev, small_count * small_page, Tegra::PTEKind::PITCH, false);

    const auto check_translations = [&](bool remapped) {
        for (size_t i = 0; i < big_count; ++i) {
            const DAddr expected =
                remapped && i == 150 ? big_dev + 0x4000'0000 : big_dev + i * big_page;
            const auto device =
                memory.GpuToCpuAddress(big_window + i * big_page + 0x120);
            REQUIRE(device.has_value());
            REQUIRE(*device == expected + 0x120);
        }
        for (size_t i = 0; i < small_count; ++i) {
            const DAddr expected =
                remapped && i == 300 ? small_dev + 0x4000'0000 : small_dev + i * small_page;
            const auto device =
                memory.GpuToCpuAddress(small_window + i * small_page + 0x80);
            REQUIRE(device.has_value());
            REQUIRE(*device == expected + 0x80);
        }
    };
    check_translations(false);

    setenv("EDEN_NX2_PORT_MEM_TLB_LARGE", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::MemTlbLarge());
    check_translations(false);
    {
        const auto [device, step] = memory.GpuToCpuSpan(small_window + 0x100, 0x3000);
        REQUIRE(device.has_value());
        REQUIRE(*device == small_dev + 0x100);
        REQUIRE(step == 0xf00);
    }

    // A remap changes the serial, so the large TLB and the last-translation cache drop old entries.
    memory.Map(big_window + 150 * big_page, big_dev + 0x4000'0000, big_page,
               Tegra::PTEKind::PITCH, true);
    memory.Unmap(small_window + 300 * small_page, small_page);
    memory.Map(small_window + 300 * small_page, small_dev + 0x4000'0000, small_page,
               Tegra::PTEKind::PITCH, false);
    {
        const auto big = memory.GpuToCpuAddress(big_window + 150 * big_page + 0x120);
        REQUIRE(big.has_value());
        REQUIRE(*big == big_dev + 0x4000'0000 + 0x120);
        const auto neighbor = memory.GpuToCpuAddress(big_window + 10 * big_page + 0x120);
        REQUIRE(neighbor.has_value());
        REQUIRE(*neighbor == big_dev + 10 * big_page + 0x120);
        const auto small = memory.GpuToCpuAddress(small_window + 300 * small_page + 0x80);
        REQUIRE(small.has_value());
        REQUIRE(*small == small_dev + 0x4000'0000 + 0x80);
        const auto small_neighbor =
            memory.GpuToCpuAddress(small_window + 301 * small_page + 0x80);
        REQUIRE(small_neighbor.has_value());
        REQUIRE(*small_neighbor == small_dev + 301 * small_page + 0x80);
    }

    unsetenv("EDEN_NX2_PORT_MEM_TLB_LARGE");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::MemTlbLarge());
    check_translations(true);
}

TEST_CASE("ReadBlockUnsafe copies across mapped big and small pages behind EDEN_NX2_PORT_SPAN_READ",
          "[video_core][memory_manager][span]") {
    const char* const previous = std::getenv("EDEN_NX2_PORT_SPAN_READ");
    const auto restore_switch = [&] {
        if (previous != nullptr) {
            setenv("EDEN_NX2_PORT_SPAN_READ", previous, 1);
        } else {
            unsetenv("EDEN_NX2_PORT_SPAN_READ");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };
    SCOPE_EXIT {
        restore_switch();
    };
    unsetenv("EDEN_NX2_PORT_SPAN_READ");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::SpanRead());
    setenv("EDEN_NX2_PORT_SPAN_READ", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::SpanRead());

    ScopedSystemTestContext context;
    Core::System system;
    REQUIRE(system.Initialize());
    // A second guest memory block made while the system's first lives replaces the service's
    // scanner thread and ends the process (texture_cache_gob_layout.cpp): use the system's.
    Core::DeviceMemory& physical = system.DeviceMemory();
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;

    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT {
        system.Kernel().UnregisterKernelObject(&process);
    };
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(20, 12);

    constexpr VAddr cpu_base = 0x8000;
    constexpr PAddr physical_base = 0x10000;
    constexpr u64 big_page = 0x10000;
    constexpr u64 small_page = 0x1000;
    constexpr u64 total_size = big_page + 2 * small_page;
    constexpr u64 pages = total_size / small_page;
    // The guest memory starts read-only and its slots need their backing before a guest write.
    Common::CommitGuestMemory(physical_base, total_size);
    u8* const backing = physical.GetPointerFromRaw<u8>(physical_base);
    for (u64 page = 0; page < pages; ++page) {
        u8* const host = physical.GetPointerFromRaw<u8>(physical_base + page * small_page);
        const VAddr virtual_address = cpu_base + page * small_page;
        table.entries.GetAndFault(virtual_address >> 12).Store(
            false, Common::PageType::Memory, 1,
            reinterpret_cast<uintptr_t>(host) - virtual_address);
    }
    for (u64 i = 0; i < total_size; ++i) {
        backing[i] = static_cast<u8>((i * 37 + 11) & 0xff);
    }
    process.GetMemory().SetCurrentPageTable(process);
    const Core::Asid asid = device_memory.RegisterProcess(&process.GetMemory());
    device_memory.BindInterface(&rasterizer);
    constexpr DAddr dev_base = 0x10000;
    SCOPE_EXIT {
        device_memory.Unmap(dev_base, total_size);
        device_memory.UnregisterProcess(asid);
    };
    device_memory.Map(dev_base, cpu_base, total_size, asid);

    constexpr GPUVAddr gpu_base = 0x4000'0000;
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, 16};
    memory.BindRasterizer(&rasterizer);
    memory.Map(gpu_base, dev_base, big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(gpu_base + big_page, dev_base + big_page, 2 * small_page,
               Tegra::PTEKind::PITCH, false);

    constexpr u64 start = 0x40;
    constexpr u64 size = total_size - 2 * start;
    std::vector<u8> out(size, 0xcd);
    memory.ReadBlockUnsafe(gpu_base + start, out.data(), size);
    const std::vector<u8> expected(backing + start, backing + start + size);
    REQUIRE(out == expected);
}

TEST_CASE("MemoryManager reports cached writes until FlushCaching behind the guard switch",
          "[video_core][memory_manager][flush_guard]") {
    const char* const previous = std::getenv("EDEN_NX2_PORT_FLUSH_GUARD");
    const auto restore_switch = [&] {
        if (previous != nullptr) {
            setenv("EDEN_NX2_PORT_FLUSH_GUARD", previous, 1);
        } else {
            unsetenv("EDEN_NX2_PORT_FLUSH_GUARD");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };
    SCOPE_EXIT {
        restore_switch();
    };
    unsetenv("EDEN_NX2_PORT_FLUSH_GUARD");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::FlushGuard());
    setenv("EDEN_NX2_PORT_FLUSH_GUARD", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::FlushGuard());

    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, 16};
    memory.BindRasterizer(&rasterizer);

    VideoCommon::InvalidationAccumulator accumulator;
    REQUIRE(accumulator.Empty());
    accumulator.Add(0x1000, 0x20);
    REQUIRE_FALSE(accumulator.Empty());
    size_t ranges = 0;
    REQUIRE(accumulator.InvalidateAll([&](GPUVAddr, size_t) { ++ranges; }));
    REQUIRE(ranges == 1);
    REQUIRE(accumulator.Empty());

    REQUIRE_FALSE(memory.HasCachedWrites());
    memory.AccumulateInvalidation(0x100000, 0x20);
    REQUIRE(memory.HasCachedWrites());
    memory.FlushCaching();
    REQUIRE_FALSE(memory.HasCachedWrites());

    const std::array<u8, 0x20> data{};
    memory.WriteConstantBufferData(0x1000, data.data(), data.size());
    REQUIRE(memory.HasCachedWrites());
    memory.WriteConstantBufferData(0x1020, data.data(), data.size());
    REQUIRE(memory.HasCachedWrites());
    memory.FlushCaching();
    REQUIRE_FALSE(memory.HasCachedWrites());
}
