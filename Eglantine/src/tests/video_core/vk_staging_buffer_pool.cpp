// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <barrier>
#include <cstdlib>
#include <exception>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "tests/video_core/vulkan_test_device.h"
#include "video_core/renderer_vulkan/blit_image.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/texture_cache/util.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

TEST_CASE("Vulkan staging: follower threads can reuse and retire the same pool",
          "[vulkan_staging_threads]") {
    VideoCore::Tests::VulkanTestDevice test;
    auto& render_thread = Settings::values.render_thread;
    const bool previous = render_thread.GetValue();
    render_thread.SetValue(true);
    SCOPE_EXIT {
        render_thread.SetValue(previous);
    };
    Vulkan::MemoryAllocator allocator(*test.device);
    Vulkan::StateTracker state_tracker;
    Vulkan::Scheduler scheduler(*test.device, state_tracker);
    if (!scheduler.RenderRecordersEnabled()) {
        SKIP("Render thread explicitly disabled in the environment");
    }
    Vulkan::StagingBufferPool pool(*test.device, allocator, scheduler, nullptr, 16);

    constexpr size_t size = 4096;
    constexpr size_t batch = 32;
    constexpr auto usage = Vulkan::MemoryUsage::Download;
    std::array<std::array<Vulkan::StagingBufferRef, batch>, 2> refs{};
    std::array<u64, 2 * batch> warmed{};
    for (size_t side = 0; side < refs.size(); ++side) {
        for (size_t i = 0; i < batch; ++i) {
            auto& ref = refs[side][i];
            ref = pool.Request(size, usage, true);
            REQUIRE(ref.buffer != VK_NULL_HANDLE);
            warmed[side * batch + i] = ref.index;
        }
    }
    for (auto& side : refs) {
        for (auto& ref : side) {
            pool.FreeDeferred(ref);
        }
    }
    std::ranges::sort(warmed);
    scheduler.Finish();

    for (u32 round = 0; round < 64; ++round) {
        std::barrier phase{2};
        std::array<std::exception_ptr, 2> errors{};
        const auto run = [&](size_t side) {
            size_t count = 0;
            phase.arrive_and_wait();
            try {
                for (auto& ref : refs[side]) {
                    ref = pool.Request(size, usage, true);
                    ++count;
                }
            } catch (...) {
                errors[side] = std::current_exception();
            }
            phase.arrive_and_wait();
            for (size_t i = 0; i < count; ++i) {
                pool.FreeDeferred(refs[side][i]);
            }
        };
        std::jthread render{run, 1};
        run(0);
        render.join();
        REQUIRE_FALSE(errors[0]);
        REQUIRE_FALSE(errors[1]);
        std::array<u64, warmed.size()> ids{};
        for (size_t side = 0; side < refs.size(); ++side) {
            for (size_t i = 0; i < batch; ++i) {
                REQUIRE(refs[side][i].buffer != VK_NULL_HANDLE);
                ids[side * batch + i] = refs[side][i].index;
            }
        }
        std::ranges::sort(ids);
        REQUIRE(ids == warmed);
        REQUIRE(pool.CachedBytes(usage) == warmed.size() * size);
        scheduler.Finish();
    }
    pool.ReleaseMemory();
    REQUIRE(pool.CachedBytes(usage) == 0);
}

namespace {

// The device stack TextureCacheRuntime needs, as vk_framebuffer_clear's harness builds it.
struct TranscodeHarness {
    TranscodeHarness()
        : allocator(*test.device), scheduler(*test.device, tracker),
          staging(*test.device, allocator, scheduler),
          descriptors(*test.device, scheduler),
          blit(*test.device, scheduler, tracker, descriptors), render_passes(*test.device),
          queue(*test.device, Vulkan::UpdateDescriptorQueue::COMPUTE_FRAME_PAYLOAD_SIZE),
          runtime(*test.device, scheduler, allocator, staging, blit, render_passes, descriptors,
                  queue) {}

    VideoCore::Tests::VulkanTestDevice test;
    Vulkan::MemoryAllocator allocator;
    Vulkan::StateTracker tracker;
    Vulkan::Scheduler scheduler;
    Vulkan::StagingBufferPool staging;
    Vulkan::DescriptorPool descriptors;
    Vulkan::BlitImageHelper blit;
    Vulkan::RenderPassCache render_passes;
    Vulkan::UpdateDescriptorQueue queue;
    Vulkan::TextureCacheRuntime runtime;
};

// A small ASTC 4x4 texture the GPU re-compresses to BC3: AccelerateImageUpload sends it through
// TranscodeAstcToBcn, the two-pass decode with no fused pass (EDEN_NX2_ASTC_FUSED is unset).
VideoCommon::ImageInfo TranscodeInfo() {
    VideoCommon::ImageInfo info;
    info.format = VideoCore::Surface::PixelFormat::ASTC_2D_4X4_UNORM;
    info.type = VideoCommon::ImageType::e2D;
    info.size = {128, 128, 1};
    info.block = {0, 4, 0};
    info.resources.levels = 1;
    info.resources.layers = 1;
    info.layer_stride = VideoCommon::CalculateLayerStride(info);
    info.maybe_unaligned_layer_stride = VideoCommon::CalculateLayerSize(info);
    return info;
}

// The same reading as TranscodeAstcToBcn: the retain is on unless the variable starts with '0'.
bool RetainSwitchInEnvironment() {
    const char* const value = std::getenv("EDEN_PS5_TRANSCODE_SOURCE_RETAIN");
    return value == nullptr || value[0] != '0';
}

// Drives the texture cache's own entry point (AccelerateImageUpload -> TranscodeAstcToBcn) with
// a source upload above the stream ring's region: the pool owns a cached buffer and Retain can
// re-stamp it. With the retain the source stays busy after its request tick completes, so the
// next request gets another buffer; without it the pool hands the source to that request.
void CheckTranscodeRetain(bool retain) {
    TranscodeHarness h;
    // A device with native ASTC keeps the image as ASTC and never reaches TranscodeAstcToBcn.
    REQUIRE_FALSE(h.test.device->IsOptimalAstcSupported());
    const VideoCommon::ImageInfo info = TranscodeInfo();
    Vulkan::Image image(h.runtime, info, 0x200000, 0);
    REQUIRE_FALSE(image.OutOfMemory());
    // A failed REQUIRE leaves this case early: drain the GPU before the image destroys, since the
    // decode still reads and writes it. Declared after the image, so this runs first on the way
    // out.
    SCOPE_EXIT {
        h.scheduler.Finish();
    };

    // Above the stream ring's region (the buffer is at most 128 MiB in 16 regions, so at most
    // 8 MiB): the pool owns a cached buffer and Retain can re-stamp it. The decoder reads only
    // the guest bytes.
    constexpr size_t size = size_t{16} << 20;
    constexpr auto usage = Vulkan::MemoryUsage::Upload;
    const u64 requested_tick = h.scheduler.CurrentTick();
    const Vulkan::StagingBufferRef source = h.staging.Request(size, usage);
    // The submission the source was requested in ends before the decode is recorded, as it does
    // when the upload waits for earlier frames.
    h.scheduler.Flush();

    const auto swizzles = VideoCommon::FullUploadSwizzles(info);
    h.runtime.AccelerateImageUpload(image, source, swizzles, 0, 0);

    h.scheduler.Wait(requested_tick);
    const Vulkan::StagingBufferRef next = h.staging.Request(size, usage);
    REQUIRE(next.buffer != VK_NULL_HANDLE);
    if (!retain) {
        REQUIRE(next.index == source.index);
        return;
    }
    REQUIRE(next.index != source.index);

    // Once the decode's submission completes, both buffers are reusable, and the two requests
    // take them both. Which one comes first is the pool's scan order, not part of the contract.
    h.scheduler.Finish();
    const Vulkan::StagingBufferRef after_a = h.staging.Request(size, usage);
    const Vulkan::StagingBufferRef after_b = h.staging.Request(size, usage);
    std::array<u64, 2> reused{after_a.index, after_b.index};
    std::array<u64, 2> expected{source.index, next.index};
    std::ranges::sort(reused);
    std::ranges::sort(expected);
    REQUIRE(reused == expected);
}

} // Anonymous namespace

// #127: the ASTC decode reads the upload buffer after a submit the request tick does not carry,
// so the source must stay busy until the decode completes. #129: the retain is on by default;
// EDEN_PS5_TRANSCODE_SOURCE_RETAIN=0 turns it off. TranscodeAstcToBcn reads the switch once at
// start, so each case runs in its own process with the environment it tests: the release job runs
// [vulkan_staging_retain] with the variable unset and [vulkan_staging_retain_off] with it set to 0.
TEST_CASE("Vulkan staging: a transcode source upload stays busy until its decode completes",
          "[vulkan_staging_retain]") {
    if (!RetainSwitchInEnvironment()) {
        SKIP("EDEN_PS5_TRANSCODE_SOURCE_RETAIN=0: the retain-off case runs instead");
    }
    CheckTranscodeRetain(true);
}

TEST_CASE("Vulkan staging: with the retain switch off the next upload reuses the transcode source",
          "[vulkan_staging_retain_off]") {
    if (RetainSwitchInEnvironment()) {
        SKIP("EDEN_PS5_TRANSCODE_SOURCE_RETAIN is not 0: the default retain case runs instead");
    }
    CheckTranscodeRetain(false);
}

// SPEC 29, #40: a scheduler flush between a stream allocation and its draw must not let the ring
// recycle the allocation's region before the flush's tick finishes (Lichii a4346bf5fa).
TEST_CASE("StreamRing: ExtendTick keeps regions busy until the flush tick completes",
          "[video_core][stream_ring_extend_tick]") {
    const char* const saved = std::getenv("EDEN_NX2_PORT_STREAM_EXTEND_TICK");
    const std::optional<std::string> saved_value =
        saved != nullptr ? std::optional<std::string>{saved} : std::nullopt;
    setenv("EDEN_NX2_PORT_STREAM_EXTEND_TICK", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::StreamExtendTick());
    SCOPE_EXIT {
        if (saved_value) {
            setenv("EDEN_NX2_PORT_STREAM_EXTEND_TICK", saved_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_STREAM_EXTEND_TICK");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    constexpr size_t RegionSize = 4096;
    constexpr size_t NumRegions = 4;
    Vulkan::StreamRing<NumRegions> ring(RegionSize * NumRegions, 256);
    u64 gpu_done = 0;
    const auto is_free = [&](u64 tick) { return gpu_done >= tick; };

    REQUIRE(ring.Allocate(RegionSize, 1, is_free) == 0);
    REQUIRE(ring.Allocate(RegionSize, 1, is_free) == RegionSize);
    REQUIRE(ring.Allocate(RegionSize, 1, is_free) == RegionSize * 2);
    REQUIRE(ring.Allocate(RegionSize - 256, 1, is_free) == RegionSize * 3);

    // The draw moved to tick 2 after a scheduler flush: every region allocated at tick 1 follows.
    ring.ExtendTick(1, 2);

    gpu_done = 1;
    REQUIRE_FALSE(ring.Allocate(256, 3, is_free).has_value());

    gpu_done = 2;
    REQUIRE(ring.Allocate(RegionSize - 256, 3, is_free) == 0);

    // With the switch off ExtendTick does nothing: the ring recycles a region at tick 1.
    setenv("EDEN_NX2_PORT_STREAM_EXTEND_TICK", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::StreamExtendTick());
    Vulkan::StreamRing<NumRegions> off_ring(RegionSize * NumRegions, 256);
    u64 off_done = 0;
    const auto off_free = [&](u64 tick) { return off_done >= tick; };
    REQUIRE(off_ring.Allocate(RegionSize, 1, off_free) == 0);
    REQUIRE(off_ring.Allocate(RegionSize, 1, off_free) == RegionSize);
    REQUIRE(off_ring.Allocate(RegionSize, 1, off_free) == RegionSize * 2);
    REQUIRE(off_ring.Allocate(RegionSize - 256, 1, off_free) == RegionSize * 3);
    off_ring.ExtendTick(1, 2);
    off_done = 1;
    REQUIRE(off_ring.Allocate(256, 3, off_free).has_value());
}

namespace {
struct TickPoolStub {
    u64 tick = 1;
    std::vector<u64> extended;

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return tick;
    }
    void ExtendTick(u64 from_tick) noexcept {
        extended.push_back(from_tick);
    }
};
} // namespace

// #131: the draw and dispatch paths extend the ticks of allocations made before a mid-configure flush.
TEST_CASE("StreamTickExtension: extends from the tick recorded before configure when on",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, true};
        pool.tick = 2; // a scheduler flush during configure advances the tick
    }
    REQUIRE(pool.extended == std::vector<u64>{1});
}

TEST_CASE("StreamTickExtension: does not extend when the switch is off",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, false};
        pool.tick = 2;
    }
    REQUIRE(pool.extended.empty());
}
