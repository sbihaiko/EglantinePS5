// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu_split.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/rasterizer_interface.h"

namespace {

class NullRasterizer : public VideoCore::RasterizerInterface {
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

TEST_CASE("A 40-bit address space maps Switch 2 VA past 128 GiB", "[memory_manager]") {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    // Nx2GpuVaEnd is 0xC000000000, so the GMMU is 40 bits. 0x2109ec0000 is the map that
    // SIGSEGV'd PageTableOp when the tables only covered NvRm's 128 GiB range.
    Tegra::MemoryManager memory{system, device_memory, 40, 1ULL << 34, 16};
    memory.BindRasterizer(&rasterizer);

    constexpr GPUVAddr gpu = 0x2109ec0000ULL;
    constexpr DAddr dev = 0x1000;
    constexpr u64 size = 0x20000;
    memory.Map(gpu, dev, size, Tegra::PTEKind::PITCH, false);
    REQUIRE(memory.GpuToCpuAddress(gpu) == dev);
    REQUIRE(memory.GpuToCpuAddress(gpu + size - 1) == dev + size - 1);

    constexpr GPUVAddr past_end = 1ULL << 40;
    memory.Map(past_end, dev, size, Tegra::PTEKind::PITCH, false);
    REQUIRE_FALSE(memory.GpuToCpuAddress(past_end).has_value());

    // A map that starts on the last valid page and crosses the end must not replace that page.
    constexpr GPUVAddr last_page = past_end - 0x1000;
    constexpr DAddr last_dev = 0x3000;
    memory.Map(last_page, last_dev, 0x1000, Tegra::PTEKind::PITCH, false);
    REQUIRE(memory.GpuToCpuAddress(last_page) == last_dev);
    memory.Map(last_page, last_dev + 0x1000, 0x2000, Tegra::PTEKind::PITCH, false);
    REQUIRE(memory.GpuToCpuAddress(last_page) == last_dev);
    // Unmap refuses the same crossing range, so the page stays mapped. A destroy that
    // released backing after this would free memory the page table still points at.
    memory.Unmap(last_page, 0x2000);
    REQUIRE(memory.GpuToCpuAddress(last_page) == last_dev);
}

TEST_CASE("Device space freed and mapped again every frame stays in place", "[memory_manager]") {
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    // The Yoshi demo frees a 1.5 MiB range and maps it again each frame. The free runs on the GPU
    // thread, so the next frame's allocation can come first.
    constexpr size_t size = 0x180000;
    DAddr previous = device_memory.Allocate(size);
    const DAddr lowest = previous;
    DAddr highest = previous;
    for (int frame = 0; frame < 1000; ++frame) {
        const DAddr next = device_memory.Allocate(size);
        device_memory.Free(previous, size);
        previous = next;
        highest = std::max(highest, next);
    }
    REQUIRE(highest - lowest <= 2 * size);

    // Another size doesn't take the freed block.
    const DAddr other = device_memory.Allocate(0x20000);
    REQUIRE(other > highest);
    device_memory.Free(previous, size);
    REQUIRE(device_memory.Allocate(size) == previous);
}

TEST_CASE("Kept device blocks go back to the allocator when it runs out", "[memory_manager]") {
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    // Fill the device space with a 1 GiB block between two others, free that block, then ask for
    // 512 MiB: no kept block has that size and the allocator has no space left.
    constexpr size_t freed_size = 1ULL << 30;
    REQUIRE(device_memory.Allocate(0x20000) != 0);
    const DAddr freed = device_memory.Allocate(freed_size);
    REQUIRE(freed != 0);
    const size_t rest =
        (1ULL << Tegra::MaxwellDeviceMemoryManager::AS_BITS) - 1 - freed - freed_size;
    REQUIRE(device_memory.Allocate(rest) != 0);
    device_memory.Free(freed, freed_size);
    REQUIRE(device_memory.Allocate(512ULL << 20) == freed);
}

TEST_CASE("An allocation fits once every kept device block is given back", "[memory_manager]") {
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    const DAddr first = device_memory.Allocate(1ULL << 30);
    REQUIRE(first != 0);
    device_memory.Free(first, 1ULL << 30);
    REQUIRE(device_memory.Allocate(63ULL << 30) == first);
}

TEST_CASE("A device allocation larger than the space fails after kept blocks are given back",
          "[memory_manager]") {
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    const DAddr first = device_memory.Allocate(1ULL << 30);
    REQUIRE(first != 0);
    device_memory.Free(first, 1ULL << 30);
    REQUIRE(device_memory.Allocate(65ULL << 30) == 0);
    REQUIRE(device_memory.Allocate(1ULL << 30) == first);
}

TEST_CASE("MaxContinuousRange and submapped ranges from the mapping runs match the page walk",
          "[memory_manager]") {
    const u64 big_page_bits = GENERATE(16ULL, 17ULL);
    CAPTURE(big_page_bits);
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    constexpr u64 address_space_bits = 32;
    constexpr GPUVAddr address_space_end = 1ULL << address_space_bits;
    Tegra::MemoryManager memory{system, device_memory, address_space_bits, 1ULL << 31,
                                big_page_bits};
    memory.BindRasterizer(&rasterizer);

    const u64 big_page = 1ULL << big_page_bits;
    constexpr u64 small_page = 0x1000;
    constexpr GPUVAddr window = 0x4000'0000;
    constexpr u64 window_size = 64ULL << 20;
    std::mt19937_64 rng{0x5eed'0000 + big_page_bits};
    const auto random = [&](u64 limit) { return std::uniform_int_distribution<u64>{0, limit - 1}(rng); };

    const auto check = [&](GPUVAddr address, size_t size) {
        CAPTURE(address, size);
        REQUIRE(memory.MaxContinuousRange(address, size) ==
                memory.MaxContinuousRangeUncached(address, size));
        REQUIRE(memory.GetMemoryLayoutSize(address) == memory.GetMemoryLayoutSizeUncached(address));
        REQUIRE(memory.GetSubmappedRange(address, size) ==
                memory.GetSubmappedRangeUncached(address, size));
        REQUIRE(memory.GetSubmappedDeviceRange(address, size) ==
                memory.GetSubmappedDeviceRangeUncached(address, size));
    };

    // Known answers first, so the comparison isn't between two zeros.
    memory.Map(window, 0x1000'0000, 4 * big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(window + 4 * big_page, 0x1000'0000 + 4 * big_page, 3 * small_page,
               Tegra::PTEKind::PITCH, false);
    REQUIRE(memory.MaxContinuousRange(window + 0x10, 16ULL << 20) ==
            4 * big_page + 3 * small_page - 0x10);
    memory.Map(window + 2 * big_page, 0x2000'0000, big_page, Tegra::PTEKind::PITCH, true);
    REQUIRE(memory.MaxContinuousRange(window + 0x10, 16ULL << 20) == 2 * big_page - 0x10);
    REQUIRE(memory.MaxContinuousRange(window + 2 * big_page, 16ULL << 20) == big_page);
    memory.MapSparse(window + 3 * big_page, big_page, true);
    REQUIRE(memory.MaxContinuousRange(window + 2 * big_page, 16ULL << 20) == big_page);
    REQUIRE(memory.MaxContinuousRange(window + 3 * big_page, 16ULL << 20) == 0);
    const auto device_segments = memory.GetSubmappedDeviceRange(window + 0x10, 4 * big_page);
    REQUIRE(device_segments.size() == 3);
    REQUIRE(device_segments[0] == std::pair<DAddr, size_t>{0x1000'0010, 2 * big_page - 0x10});
    REQUIRE(device_segments[1] == std::pair<DAddr, size_t>{0x2000'0000, big_page});
    REQUIRE(device_segments[2] == std::pair<DAddr, size_t>{0x1000'0000 + 4 * big_page, 0x10});
    memory.Unmap(window, 8 * big_page);
    REQUIRE(memory.MaxContinuousRange(window, 16ULL << 20) == 0);
    REQUIRE(memory.GetSubmappedRange(window, 16ULL << 20).empty());

    // Pages contiguous in GPU memory and mapped backwards in device memory: one segment each.
    for (u64 page = 0; page < 4; ++page) {
        memory.Map(window + page * small_page, 0x3000'0000 + (3 - page) * small_page, small_page,
                   Tegra::PTEKind::PITCH, false);
    }
    REQUIRE(memory.GetSubmappedRange(window + 0x800, 3 * small_page).size() == 4);
    memory.Unmap(window, 4 * small_page);

    DAddr next_device = 0x1000'0000;
    u64 nonzero = 0;
    u64 queries = 0;
    for (int op = 0; op < 400; ++op) {
        const bool big = random(2) == 0;
        const u64 granule = big ? big_page : small_page;
        GPUVAddr address = window + random(window_size / granule) * granule;
        u64 size = (1 + random(64)) * granule;
        if (random(8) == 0) {
            // Unaligned to the page size the operation uses (mapped by whole pages anyway).
            address = window + random(window_size / small_page) * small_page;
            size = (1 + random(256)) * small_page;
        }
        size = (std::min)(size, window + window_size - address);
        const u32 kind = static_cast<u32>(random(4));
        const Tegra::PTEKind pte_kind = kind == 0 ? Tegra::PTEKind::GENERIC_16BX2
                                                  : Tegra::PTEKind::PITCH;
        switch (random(10)) {
        case 0:
        case 1:
        case 2:
            // Continues the last device range: merges with a neighbour mapped just before.
            memory.Map(address, next_device, size, pte_kind, big);
            next_device += size;
            break;
        case 3:
        case 4:
            next_device = 0x1000'0000 + random(0x4000'0000 / small_page) * small_page;
            memory.Map(address, next_device, size, pte_kind, big);
            next_device += size;
            break;
        case 5:
            // Remaps over the same GPU range with the device range shifted by a page.
            memory.Map(address, next_device + small_page, size, pte_kind, big);
            break;
        case 6:
            memory.MapSparse(address, size, big);
            break;
        default:
            memory.Unmap(address, (std::min)(size, 1 + random(16) * small_page + random(2) * 0x10));
            break;
        }
        for (int query = 0; query < 300; ++query) {
            const GPUVAddr query_address = window - 0x10000 + random(window_size + 0x20000);
            size_t query_size;
            switch (random(4)) {
            case 0:
                query_size = 1 + random(0x100);
                break;
            case 1:
                query_size = 1 + random(0x40000);
                break;
            case 2:
                query_size = 8ULL << 20;
                break;
            default:
                query_size = 1 + random(64ULL << 20);
                break;
            }
            check(query_address, query_size);
            nonzero += memory.MaxContinuousRangeUncached(query_address, query_size) != 0;
            ++queries;
        }
    }
    REQUIRE(nonzero > queries / 10);

    for (const auto& [address, size] : {
             std::pair<GPUVAddr, size_t>{0, 0},
             std::pair<GPUVAddr, size_t>{window, 0},
             std::pair<GPUVAddr, size_t>{address_space_end - 1, 1},
             std::pair<GPUVAddr, size_t>{address_space_end - 1, 2},
             std::pair<GPUVAddr, size_t>{address_space_end, 1},
             std::pair<GPUVAddr, size_t>{window, address_space_end},
             std::pair<GPUVAddr, size_t>{window, (std::numeric_limits<size_t>::max)()},
             std::pair<GPUVAddr, size_t>{(std::numeric_limits<u64>::max)(), 2}}) {
        check(address, size);
    }

    // Mappings at the top of the address space.
    memory.Map(address_space_end - 2 * big_page, 0x3000'0000, 2 * big_page, Tegra::PTEKind::PITCH,
               true);
    for (const u64 back : {u64{1}, u64{0x10}, big_page, 2 * big_page}) {
        check(address_space_end - back, back);
        check(address_space_end - back, back + 1);
    }
}

TEST_CASE("Reads of GPU pages over unmapped device memory return zeros", "[memory_manager]") {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    constexpr u64 big_page_bits = 16;
    constexpr u64 big_page = 1ULL << big_page_bits;
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, big_page_bits};
    memory.BindRasterizer(&rasterizer);

    // Device addresses nothing backs, like a Switch 2 sparse block nobody wrote yet.
    constexpr GPUVAddr window = 0x4000'0000;
    memory.Map(window, 0x1000'0000, 3 * big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(window + 3 * big_page, 0x2000'0000, 2 * 0x1000, Tegra::PTEKind::PITCH, false);

    const size_t size = 3 * big_page + 2 * 0x1000 - 0x40;
    std::vector<u8> bytes(size, 0xcd);
    memory.ReadBlockUnsafe(window + 0x40, bytes.data(), size);
    REQUIRE(std::ranges::all_of(bytes, [](u8 value) { return value == 0; }));

    std::vector<u32> words(0x400, 0xcdcdcdcd);
    memory.ReadWordsUnsafe(window + big_page - 0x800, words.data(), words.size());
    REQUIRE(std::ranges::all_of(words, [](u32 value) { return value == 0; }));

    std::ranges::fill(bytes, u8{0xcd});
    memory.ReadBlock(window, bytes.data(), size);
    REQUIRE(std::ranges::all_of(bytes, [](u8 value) { return value == 0; }));
}

TEST_CASE("Device unmaps wait for deferred page count changes", "[memory_manager]") {
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    device_memory.BindInterface(&rasterizer);

    device_memory.BeginDeferredCachedUpdates();
    std::atomic<bool> unmapped{};
    std::thread unmapper{[&] {
        device_memory.Unmap(0x10000, 0x1000);
        unmapped = true;
    }};
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(unmapped);
    device_memory.EndDeferredCachedUpdates();
    unmapper.join();
    REQUIRE(unmapped);
}

namespace {

class RecordingRasterizer final : public NullRasterizer {
public:
    struct Call {
        DAddr addr;
        u64 size;
        u8 first_byte_observed{};
    };

    explicit RecordingRasterizer(Tegra::MaxwellDeviceMemoryManager& device_memory_)
        : device_memory{device_memory_} {}

    void FlushRegion(DAddr addr, u64 size, VideoCommon::CacheType) override {
        flushes.push_back(Call{addr, size, SampleByte(addr)});
    }
    bool MustFlushRegion(DAddr addr, u64 size, VideoCommon::CacheType) override {
        dirty_checks.push_back(Call{addr, size, SampleByte(addr)});
        return dirty_target != 0 && addr <= dirty_target && dirty_target < addr + size;
    }
    void PrepareRegionWrite(DAddr addr, u64 size, VideoCommon::CacheType) override {
        prepares.push_back(Call{addr, size, SampleByte(addr)});
    }
    void InvalidateRegion(DAddr addr, u64 size, VideoCommon::CacheType) override {
        invalidations.push_back(Call{addr, size, SampleByte(addr)});
    }

    void ClearCalls() {
        flushes.clear();
        prepares.clear();
        invalidations.clear();
        dirty_checks.clear();
    }

    DAddr dirty_target{};
    std::vector<Call> flushes;
    std::vector<Call> prepares;
    std::vector<Call> invalidations;
    std::vector<Call> dirty_checks;

private:
    u8 SampleByte(DAddr addr) {
        u8 value{};
        device_memory.ReadKept(addr, &value, sizeof(value));
        return value;
    }

    Tegra::MaxwellDeviceMemoryManager& device_memory;
};

struct CallRange {
    DAddr addr;
    u64 size;
};

void RequireCalls(const std::vector<RecordingRasterizer::Call>& calls,
                  const std::vector<CallRange>& expected) {
    REQUIRE(calls.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        REQUIRE(calls[i].addr == expected[i].addr);
        REQUIRE(calls[i].size == expected[i].size);
    }
}

void RunCoalescingScenario(bool coalesced) {
    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    RecordingRasterizer rasterizer{device_memory};
    constexpr u64 big_page_bits = 16;
    constexpr u64 small_page = 0x1000;
    constexpr u64 big_page = 1ULL << big_page_bits;
    Tegra::MemoryManager memory{system, device_memory, 40, 1ULL << 34, big_page_bits};
    memory.BindRasterizer(&rasterizer);

    // Back 256 KiB of device memory with distinct bytes via kept writes.
    constexpr DAddr dev_base = 0x1000'0000;
    constexpr size_t backing_size = 4 * big_page;
    device_memory.KeepWrites(dev_base, backing_size);
    std::vector<u8> init_page(small_page);
    for (size_t off = 0; off < backing_size; off += small_page) {
        std::memset(init_page.data(), static_cast<u8>((off / small_page) + 1), small_page);
        REQUIRE(device_memory.WriteKept(dev_base + off, init_page.data(), small_page));
    }

    // One 64 KiB big page, then four 4 KiB short pages on the next device bytes.
    // Switch on: one 80 KiB run. Switch off: one call per page.
    constexpr GPUVAddr va_contig = 0x2000'0000;
    constexpr u64 contig_size = big_page + 4 * small_page;
    memory.Map(va_contig, dev_base, big_page, Tegra::PTEKind::PITCH, true);
    memory.Map(va_contig + big_page, dev_base + big_page, 4 * small_page, Tegra::PTEKind::PITCH,
               false);

    const std::vector<CallRange> contig_runs =
        coalesced ? std::vector<CallRange>{{dev_base, contig_size}}
                  : std::vector<CallRange>{{dev_base, big_page},
                                           {dev_base + big_page, small_page},
                                           {dev_base + big_page + 1 * small_page, small_page},
                                           {dev_base + big_page + 2 * small_page, small_page},
                                           {dev_base + big_page + 3 * small_page, small_page}};
    const std::vector<CallRange> contig_dirty_checks =
        coalesced ? std::vector<CallRange>{{dev_base, contig_size}}
                  : std::vector<CallRange>{{dev_base, big_page},
                                           {dev_base + big_page, small_page},
                                           {dev_base + big_page + 1 * small_page, small_page},
                                           {dev_base + big_page + 2 * small_page, small_page}};

    rasterizer.ClearCalls();
    memory.FlushRegion(va_contig, contig_size, VideoCommon::CacheType::TextureCache);
    RequireCalls(rasterizer.flushes, contig_runs);

    rasterizer.ClearCalls();
    memory.InvalidateRegion(va_contig, contig_size, VideoCommon::CacheType::All);
    RequireCalls(rasterizer.invalidations, contig_runs);

    rasterizer.ClearCalls();
    rasterizer.dirty_target = dev_base + big_page + 2 * small_page;
    REQUIRE(memory.IsMemoryDirty(va_contig, contig_size, VideoCommon::CacheType::BufferCache));
    RequireCalls(rasterizer.dirty_checks, contig_dirty_checks);

    std::vector<u8> read_out(contig_size, 0);
    rasterizer.ClearCalls();
    memory.ReadBlock(va_contig, read_out.data(), read_out.size(), VideoCommon::CacheType::All);
    RequireCalls(rasterizer.flushes, contig_runs);
    REQUIRE(read_out[0] == 1);
    REQUIRE(read_out[big_page] == static_cast<u8>((big_page / small_page) + 1));

    std::vector<u8> write_in(contig_size, 0xA5);
    rasterizer.ClearCalls();
    memory.WriteBlock(va_contig, write_in.data(), write_in.size(), VideoCommon::CacheType::All);
    RequireCalls(rasterizer.prepares, contig_runs);
    RequireCalls(rasterizer.invalidations, contig_runs);
    REQUIRE(rasterizer.prepares[0].first_byte_observed == 1); // Before the guest DRAM write.
    REQUIRE(rasterizer.invalidations[0].first_byte_observed == 0xA5); // After the write.

    // Page 0 and page 1 are contiguous; page 2 is an unmapped hole. Page 3 starts where page 1
    // ends, but the hole separates them. Pages 4 and 5 map the same device bytes.
    constexpr GPUVAddr va_split = 0x3000'0000;
    memory.Map(va_split + 0 * small_page, dev_base + 0 * small_page, 2 * small_page,
               Tegra::PTEKind::PITCH, false);
    memory.Map(va_split + 3 * small_page, dev_base + 2 * small_page, small_page,
               Tegra::PTEKind::PITCH, false);
    memory.Map(va_split + 4 * small_page, dev_base + 5 * small_page, small_page,
               Tegra::PTEKind::PITCH, false);
    memory.Map(va_split + 5 * small_page, dev_base + 5 * small_page, small_page,
               Tegra::PTEKind::PITCH, false);

    const std::vector<CallRange> split_runs =
        coalesced ? std::vector<CallRange>{{dev_base, 2 * small_page},
                                           {dev_base + 2 * small_page, small_page},
                                           {dev_base + 5 * small_page, small_page},
                                           {dev_base + 5 * small_page, small_page}}
                  : std::vector<CallRange>{{dev_base, small_page},
                                           {dev_base + 1 * small_page, small_page},
                                           {dev_base + 2 * small_page, small_page},
                                           {dev_base + 5 * small_page, small_page},
                                           {dev_base + 5 * small_page, small_page}};

    rasterizer.ClearCalls();
    memory.FlushRegion(va_split, 6 * small_page, VideoCommon::CacheType::TextureCache);
    RequireCalls(rasterizer.flushes, split_runs);

    rasterizer.ClearCalls();
    memory.InvalidateRegion(va_split, 6 * small_page, VideoCommon::CacheType::BufferCache);
    RequireCalls(rasterizer.invalidations, split_runs);

    // The read zeroes the hole and returns the exact bytes of every other page.
    std::memset(init_page.data(), 0x5C, small_page);
    REQUIRE(device_memory.WriteKept(dev_base + 5 * small_page, init_page.data(), small_page));
    std::vector<u8> split_read(6 * small_page, 0xFF);
    rasterizer.ClearCalls();
    memory.ReadBlock(va_split, split_read.data(), split_read.size(), VideoCommon::CacheType::All);
    RequireCalls(rasterizer.flushes, split_runs);
    REQUIRE(split_read[0] == 0xA5);
    REQUIRE(split_read[2 * small_page] == 0);
    REQUIRE(split_read[3 * small_page - 1] == 0);
    REQUIRE(split_read[4 * small_page] == 0x5C);
    REQUIRE(split_read[5 * small_page] == 0x5C);

    std::vector<u8> split_write(6 * small_page, 0);
    std::memset(split_write.data() + 0 * small_page, 0x11, 2 * small_page);
    std::memset(split_write.data() + 2 * small_page, 0x22, small_page);
    std::memset(split_write.data() + 3 * small_page, 0x33, small_page);
    std::memset(split_write.data() + 4 * small_page, 0x44, small_page);
    std::memset(split_write.data() + 5 * small_page, 0x55, small_page);
    rasterizer.ClearCalls();
    memory.WriteBlock(va_split, split_write.data(), split_write.size(),
                      VideoCommon::CacheType::All);
    RequireCalls(rasterizer.prepares, split_runs);
    RequireCalls(rasterizer.invalidations, split_runs);
    const auto read_kept_byte = [&](DAddr addr) {
        u8 value = 0;
        REQUIRE(device_memory.ReadKept(addr, &value, sizeof(value)));
        return value;
    };
    REQUIRE(read_kept_byte(dev_base + 0 * small_page) == 0x11);
    REQUIRE(read_kept_byte(dev_base + 1 * small_page) == 0x11);
    REQUIRE(read_kept_byte(dev_base + 2 * small_page) == 0x33);
    REQUIRE(read_kept_byte(dev_base + 5 * small_page) == 0x55); // The later alias wins.

    // An unsafe write skips both PrepareRegionWrite and InvalidateRegion in either mode.
    std::vector<u8> unsafe_write(2 * small_page, 0x6A);
    rasterizer.ClearCalls();
    memory.WriteBlockUnsafe(va_split, unsafe_write.data(), unsafe_write.size());
    REQUIRE(rasterizer.prepares.empty());
    REQUIRE(rasterizer.invalidations.empty());
    REQUIRE(read_kept_byte(dev_base + 0 * small_page) == 0x6A);
    REQUIRE(read_kept_byte(dev_base + 1 * small_page) == 0x6A);
}

} // namespace

TEST_CASE("MemoryManager coalesces contiguous device runs across Flush, Invalidate, Read, Write",
          "[memory_manager]") {
    const std::optional<std::string> previous = [] {
        const char* const value = std::getenv("EDEN_NX2_PORT_MEM_RUNS");
        return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
    }();
    SCOPE_EXIT {
        if (previous) {
            setenv("EDEN_NX2_PORT_MEM_RUNS", previous->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_MEM_RUNS");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    SECTION("With the switch off, each mapped page makes its own call") {
        unsetenv("EDEN_NX2_PORT_MEM_RUNS");
        VideoCore::PortSwitches::ReadSwitch();
        REQUIRE_FALSE(VideoCore::PortSwitches::MemRuns());
        RunCoalescingScenario(false);
    }
    SECTION("With the switch on, each contiguous device run makes one call") {
        setenv("EDEN_NX2_PORT_MEM_RUNS", "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
        REQUIRE(VideoCore::PortSwitches::MemRuns());
        RunCoalescingScenario(true);
    }
}

TEST_CASE("An unsafe write makes no StampWrite call when nothing tracks its range",
          "[memory_manager]") {
    const std::optional<std::string> previous = [] {
        const char* const value = std::getenv("EDEN_NX2_PORT_WRITE_PREPASS_SKIP");
        return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
    }();
    SCOPE_EXIT {
        if (previous) {
            setenv("EDEN_NX2_PORT_WRITE_PREPASS_SKIP", previous->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_WRITE_PREPASS_SKIP");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    ScopedSystemTestContext context;
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    NullRasterizer rasterizer;
    constexpr u64 big_page_bits = 16;
    constexpr u64 small_page = 0x1000;
    constexpr size_t size = 2 * small_page;
    constexpr DAddr dev_base = 0x1000'0000;
    constexpr GPUVAddr va = 0x2000'0000;
    Tegra::MemoryManager memory{system, device_memory, 40, 1ULL << 34, big_page_bits};
    memory.BindRasterizer(&rasterizer);
    device_memory.KeepWrites(dev_base, size);
    memory.Map(va, dev_base, size, Tegra::PTEKind::PITCH, false);
    const std::vector<u8> bytes(size, 0x6A);

    SECTION("With the switch off, the unsafe write still stamps the mapped pages") {
        unsetenv("EDEN_NX2_PORT_WRITE_PREPASS_SKIP");
        VideoCore::PortSwitches::ReadSwitch();
        REQUIRE_FALSE(VideoCore::PortSwitches::WritePrepassSkip());
        const u64 before = VideoCommon::GpuSplit::StampWriteCalls();
        memory.WriteBlockUnsafe(va, bytes.data(), size);
        REQUIRE(VideoCommon::GpuSplit::StampWriteCalls() > before);
    }
    SECTION("With the switch on, the unsafe write makes no StampWrite call and still lands") {
        setenv("EDEN_NX2_PORT_WRITE_PREPASS_SKIP", "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
        REQUIRE(VideoCore::PortSwitches::WritePrepassSkip());
        const u64 before = VideoCommon::GpuSplit::StampWriteCalls();
        memory.WriteBlockUnsafe(va, bytes.data(), size);
        REQUIRE(VideoCommon::GpuSplit::StampWriteCalls() == before);
        u8 landed = 0;
        REQUIRE(device_memory.ReadKept(dev_base + small_page, &landed, sizeof(landed)));
        REQUIRE(landed == 0x6A);
    }
}
