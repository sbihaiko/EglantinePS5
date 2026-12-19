// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <climits>
#include <mutex>

#include "common/common_types.h"
#include "video_core/buffer_cache/command_arena.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_entries.h"
#include "video_core/renderer_vulkan/vk_stream_ring.h"

#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class Scheduler;

struct StagingBufferRef {
    VkBuffer buffer;
    VkDeviceAddress device_address;
    VkDeviceSize offset;
    std::span<u8> mapped_span;
    MemoryUsage usage;
    u32 log2_level;
    u64 index;
    u64 stream_epoch0{};
    u64 stream_epoch1{};
};

class StagingBufferPool {
public:
    static constexpr size_t NUM_SYNCS = 16;

    /// clock: the buffer side's pool (EDEN_NX2_BUFFER_ARENA) tags its memory with the arena's
    /// stamps instead of scheduler ticks. Two pools share one stream buffer's size (divisor 2).
    /// unshared: true for a pool owned exclusively by one thread (e.g. GPURender uniform stream).
    /// EDEN_NX2_PORT_STAGING_UNSHARED (#38) makes it turn the shared pool off.
    explicit StagingBufferPool(const Device& device, MemoryAllocator& memory_allocator,
                               Scheduler& scheduler,
                               const VideoCommon::ArenaClock* clock = nullptr,
                               u32 stream_divisor = 1, bool unshared = false);
    ~StagingBufferPool();

    StagingBufferRef Request(size_t size, MemoryUsage usage, bool deferred = false);
    void FreeDeferred(StagingBufferRef& ref) noexcept;
    /// Extends stream and staging allocations made at or after `from_tick` to now when a
    /// scheduler flush happened while recording.
    void ExtendTick(u64 from_tick) noexcept;
    /// EDEN_NX2_PORT_DEFERRED_RENDER (#38): true while a stream range still lives in unrecycled
    /// regions of the stream ring; TouchStreamRange extends their lifetime to now.
    [[nodiscard]] bool IsStreamRangeReusable(VkDeviceSize offset, size_t size, u64 epoch0,
                                             u64 epoch1) const noexcept {
        const auto lock = LockSharedPool();
        return stream_ring.IsRangeReusable(static_cast<size_t>(offset), size, epoch0, epoch1);
    }

    void TouchStreamRange(VkDeviceSize offset, size_t size) noexcept {
        const auto lock = LockSharedPool();
        stream_ring.TouchRange(static_cast<size_t>(offset), size, Now());
    }

    /// The tick the next allocation is tagged with.
    [[nodiscard]] u64 CurrentTick() const noexcept {
        return Now();
    }

    /// Keeps a buffer that recorded work still reads busy until the work recorded so far completes.
    void Retain(const StagingBufferRef& ref);

    [[nodiscard]] VkBuffer StreamBuf() const noexcept {
        return *stream_buffer;
    }

    [[nodiscard]] size_t StreamRegionSize() const noexcept {
        return stream_ring.RegionSize();
    }

    void TickFrame();
    void ReleaseCompleted();

    /// Out of device memory: waits for the submitted work without submitting, then frees every
    /// staging buffer the GPU is done with. Those handed out since the last submit stay.
    void ReleaseMemory();

    /// Bytes of the cached staging buffers of a kind, idle or in use (EDEN_NX2_MEM_TRACE).
    [[nodiscard]] u64 CachedBytes(MemoryUsage usage);

private:
    struct StreamBufferCommit {
        size_t upper_bound;
        u64 tick;
    };

    struct StagingBuffer {
        vk::Buffer buffer;
        VkDeviceAddress device_address;
        std::span<u8> mapped_span;
        VkDeviceSize size{};
        MemoryUsage usage;
        u32 log2_level;
        u64 index;
        u64 tick = 0;
        /// The pool frame (frame_count) that last handed it out, or took it back from a deferred
        /// use. EDEN_STAGING_KEEP_FRAMES reads it; nothing else does.
        u64 last_use_frame = 0;
        bool retired{};

        StagingBufferRef Ref() const noexcept {
            return {
                .buffer = *buffer,
                .device_address = device_address,
                .offset = 0,
                .mapped_span = mapped_span,
                .usage = usage,
                .log2_level = log2_level,
                .index = index,
            };
        }
    };

    static constexpr size_t NUM_LEVELS = sizeof(size_t) * CHAR_BIT;
    using StagingBuffers = StagingBufferEntries<StagingBuffer>;
    using StagingBuffersCache = std::array<StagingBuffers, NUM_LEVELS>;

    StagingBufferRef GetStreamBuffer(size_t size);

    /// Calls `f` with a predicate saying whether the GPU is past a stream buffer region's tick.
    /// Without an arena clock it reads the GPU's tick once for the whole scan; with one it asks
    /// the clock per region.
    template <typename F>
    auto WithRegionFree(F&& f) const;

    StagingBufferRef GetStagingBuffer(size_t size, MemoryUsage usage, bool deferred = false);

    std::optional<StagingBufferRef> TryGetReservedBuffer(size_t size, MemoryUsage usage,
                                                         bool deferred);

    StagingBufferRef CreateStagingBuffer(size_t size, MemoryUsage usage, bool deferred);

    StagingBuffersCache& GetCache(MemoryUsage usage);

    void ReleaseCache(MemoryUsage usage);

    [[nodiscard]] std::unique_lock<std::mutex> LockSharedPool() const;
    void ReleaseMemoryLocked();

    /// Frees every staging buffer the GPU is done with, of every kind (out of memory).
    void ReleaseIdleBuffers();

    void ReleaseLevel(StagingBuffersCache& cache, size_t log2);
    [[nodiscard]] u64 Now() const noexcept;
    [[nodiscard]] bool IsFree(u64 tick) const noexcept;

    const Device& device;
    MemoryAllocator& memory_allocator;
    Scheduler& scheduler;
    const VideoCommon::ArenaClock* clock;
    const bool shared_pool;
    mutable std::mutex pool_mutex;

    vk::Buffer stream_buffer;
    VkDeviceAddress stream_buffer_address{};
    std::span<u8> stream_pointer;
    VkDeviceSize stream_buffer_size;

    StreamRing<NUM_SYNCS> stream_ring;

    StagingBuffersCache device_local_cache;
    StagingBuffersCache upload_cache;
    StagingBuffersCache download_cache;

    size_t current_delete_level = 0;
    /// TickFrame calls so far: the frame the buffers handed out now belong to.
    u64 frame_count = 0;
    /// EDEN_STAGING_KEEP counters of this pool. Each pool of the buffer arena has its own, so the
    /// "1st, 2nd, 4th ... frame" line and its percentages describe this pool alone.
    u64 keep_frames_seen = 0;
    u64 keep_total_bytes = 0;
    u64 keep_frames_released = 0;
    u64 keep_frames_kept = 0;
    u64 buffer_index = 0;
    u64 unique_ids{};
};

} // namespace Vulkan
