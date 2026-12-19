// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <initializer_list>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include <fmt/ranges.h>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/bit_util.h"
#include "common/common_types.h"
#include "common/literals.h"
#include "common/logging.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_profile.h"
#include "video_core/nx2_staging_shared.h"
#include "video_core/nx2_stutter_trace.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include <atomic>
#include <cstdio>
#include "performance.h"
#include "staging_buffers.h"

namespace Vulkan {
namespace {

using namespace Common::Literals;

// Maximum potential alignment of a Vulkan buffer
constexpr VkDeviceSize MAX_ALIGNMENT = 256;

// Stream buffer size in bytes
// *NIX drivers are more sensitive to increased buffers for streaming.
// Windows ones however, can intake bigger buffers and generally do not OOM.
// - GTX 960 on Windows will not OOM with 256mib
// - GT 1030 on ^NIX will OOM with 256mib
#if defined(__FreeBSD__)
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 128_MiB;
#else
// 128 MiB on Windows too: 256 MiB sat mostly unused in device memory on Switch 2 titles.
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 128_MiB;
#endif

// Unused space after the end of the stream buffer. Constant buffers are bound from it and the
// shaders declare each one at its full 64 KiB, so Metal checks 64 KiB from the binding offset
// against the end of the buffer ("argument c3[0] ... has space for 26624 bytes, but argument has a
// length(65536)"). The tail is never handed out, so every binding has the full 64 KiB behind it.
constexpr VkDeviceSize STREAM_BUFFER_TAIL = 64_KiB;

// (EglantinePS5) EDEN_STREAM_BUFFER_MIB=<MiB> (unset or 0: off, the 128 MiB above): the size of
// the stream buffer, from 16 to 128 MiB. The buffer is one allocation that stays for the whole
// session in the pool the guest's memory shares. It is a ring of 16 regions, and an upload larger
// than one region takes a staging buffer instead, so a smaller ring sends more uploads there
// (64 MiB: uploads over 4 MiB; 128 MiB: over 8 MiB). The data and the draws stay the same.
VkDeviceSize StreamBufferSizeSwitch() {
    static const VkDeviceSize bytes = []() -> VkDeviceSize {
        const char* const value = std::getenv("EDEN_STREAM_BUFFER_MIB");
        const unsigned long long mib = value != nullptr ? std::strtoull(value, nullptr, 10) : 0ULL;
        if (mib == 0) {
            return 0;
        }
        return static_cast<VkDeviceSize>((std::min)((std::max)(mib, 16ULL), 128ULL)) << 20;
    }();
    return bytes;
}

// (EglantinePS5) EDEN_STAGING_KEEP_MIB=<MiB> (unset or not a number: off; 0 is a valid cap): the
// most memory the idle staging buffers of one pool may hold after a frame. TickFrame lets go of idle buffers,
// largest first, until the rest is at or under the cap. Only buffers the GPU is done with go, as
// in the sweeps above it; one in use or handed out deferred stays.
constexpr u64 STAGING_KEEP_OFF = ~u64{0};
u64 StagingKeepSwitch() {
    static const u64 bytes = []() -> u64 {
        const char* const value = std::getenv("EDEN_STAGING_KEEP_MIB");
        if (value == nullptr) {
            return STAGING_KEEP_OFF;
        }
        char* end = nullptr;
        const unsigned long long mib = std::strtoull(value, &end, 10);
        if (end == value) {
            return STAGING_KEEP_OFF; // no digits: a cap of 0 would let every idle buffer go
        }
        return (std::min)(mib, 1ULL << 20) << 20;
    }();
    return bytes;
}

// (EglantinePS5) EDEN_STAGING_KEEP_FRAMES=<n> (unset, 0 or not a number: off; 1 to 600), for the
// cap above: it lets go of an idle buffer only when the pool's last n frames neither handed it out
// nor took it back from a deferred use. With no age rule the cap freed 16-28 MiB at the end of
// nearly every frame, which the next frame made again (Ocarina of Time, cap 32). The buffers the
// last n frames used count in the idle total but stay, so the idle ones can hold more than the
// cap. The sweeps before the cap, and the ones of a short pool, do not look at the age.
u64 StagingKeepFramesSwitch() {
    static const u64 keep_frames = []() -> u64 {
        const char* const value = std::getenv("EDEN_STAGING_KEEP_FRAMES");
        const unsigned long long asked =
            value != nullptr ? std::strtoull(value, nullptr, 10) : 0ULL;
        if (asked == 0) {
            return 0;
        }
        const unsigned long long age = (std::min)(asked, 600ULL);
        std::fprintf(stderr, "EDEN_STAGING_KEEP_FRAMES=%llu%s\n", age,
                     StagingKeepSwitch() == STAGING_KEEP_OFF
                         ? " (no effect: EDEN_STAGING_KEEP_MIB is off)"
                         : "");
        return age;
    }();
    return keep_frames;
}

size_t GetStreamBufferSize(const Device& device) {
    if (const VkDeviceSize asked = StreamBufferSizeSwitch(); asked != 0) {
        return static_cast<size_t>(asked);
    }
    if (!device.HasDebuggingToolAttached()) {
        if (device.IsIntegrated()) {
            // An integrated GPU's device-local host-visible heap can be no bigger than the stream
            // buffer (Radeon 780M: 256 MiB, 243 MiB budget), which then sat over that budget.
            // Leave a quarter of it free.
            VkDeviceSize heap_size = 0;
            ForEachDeviceLocalHostVisibleHeap(
                device, [&heap_size](size_t, VkMemoryHeap& heap) {
                    heap_size = (std::max)(heap_size, heap.size);
                });
            if (heap_size != 0 && heap_size <= MAX_STREAM_BUFFER_SIZE) {
                return Common::AlignUp(heap_size * 3 / 4, MAX_ALIGNMENT);
            }
        }
        return MAX_STREAM_BUFFER_SIZE;
    }

    VkDeviceSize size{0};
    bool has_device_local_host_visible_heap{};
    ForEachDeviceLocalHostVisibleHeap(device, [&size, &has_device_local_host_visible_heap](
                                                  size_t index, VkMemoryHeap& heap) {
        has_device_local_host_visible_heap = true;
        size = (std::max)(size, heap.size);
    });
    if (has_device_local_host_visible_heap) {
        // If rebar is not supported, cut the max heap size to 40%. This will allow 2 captures to be
        // loaded at the same time in RenderDoc. If rebar is supported, this shouldn't be an issue
        // as the heap will be much larger.
        if (size <= MAX_STREAM_BUFFER_SIZE) {
            size = size * 40 / 100;
        }
    } else {
        size = MAX_STREAM_BUFFER_SIZE;
    }
    return (std::min)(Common::AlignUp(size, MAX_ALIGNMENT), MAX_STREAM_BUFFER_SIZE);
}
} // Anonymous namespace

StagingBufferPool::StagingBufferPool(const Device& device_, MemoryAllocator& memory_allocator_,
                                     Scheduler& scheduler_, const VideoCommon::ArenaClock* clock_,
                                     u32 stream_divisor, bool unshared)
    : device{device_}, memory_allocator{memory_allocator_}, scheduler{scheduler_}, clock{clock_},
      shared_pool{VideoCommon::Nx2StagingPoolShared(VideoCore::PortSwitches::StagingUnshared(),
                                                    unshared, clock != nullptr,
                                                    scheduler.RenderRecordersEnabled())},
      stream_buffer_size{Common::AlignDown(GetStreamBufferSize(device) / stream_divisor,
                                           MAX_ALIGNMENT)},
      stream_ring{stream_buffer_size, MAX_ALIGNMENT} {
    VkBufferCreateInfo stream_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = stream_buffer_size + STREAM_BUFFER_TAIL,
        // Transfer destination too: GPU-written list words are copied over their placeholders
        // in the constant buffers streamed here (Nx2ListSlots::PatchUniform).
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    stream_buffer = memory_allocator.CreateBuffer(stream_ci, MemoryUsage::Stream);
    if (device.NamesObjects()) {
        stream_buffer.SetObjectNameEXT("Stream Buffer");
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_buffer_address = device.GetLogical().GetBufferDeviceAddress(*stream_buffer);
    }
    stream_pointer = stream_buffer.Mapped();
    ASSERT_MSG(!stream_pointer.empty(), "Stream buffer must be host visible!");
}

StagingBufferPool::~StagingBufferPool() = default;

std::unique_lock<std::mutex> StagingBufferPool::LockSharedPool() const {
    std::unique_lock lock{pool_mutex, std::defer_lock};
    if (shared_pool) {
        lock.lock();
    }
    return lock;
}

u64 StagingBufferPool::Now() const noexcept {
    return clock ? clock->Now() : scheduler.CurrentTick();
}

bool StagingBufferPool::IsFree(u64 tick) const noexcept {
    if (!clock) {
        return scheduler.IsFree(tick);
    }
    return clock->IsFree(tick, [this](u64 real) { return scheduler.IsFree(real); });
}

void StagingBufferPool::Retain(const StagingBufferRef& ref) {
    const auto lock = LockSharedPool();
    if (ref.buffer == StreamBuf()) {
        stream_ring.Retain(static_cast<size_t>(ref.offset), ref.mapped_span.size(), Now());
        return;
    }
    if (ref.log2_level < NUM_LEVELS) {
        for (StagingBuffer& entry : GetCache(ref.usage)[ref.log2_level].entries) {
            if (entry.index == ref.index) {
                entry.tick = Now();
                return;
            }
        }
    }
    // A buffer handed out deferred sits in the cache's deferred map, not in entries, so no entry
    // takes the stamp. Name the miss (EDEN_STAGING_RETAIN_MISS, the first 8): the caller retains a
    // buffer this cache does not hand out by tick, and could see it reused before its work.
    static std::atomic<unsigned> misses{0};
    if (misses.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::fprintf(stderr, "EDEN_STAGING_RETAIN_MISS usage=%u level=%u index=%llu\n",
                     unsigned(ref.usage), unsigned(ref.log2_level),
                     static_cast<unsigned long long>(ref.index));
    }
}

// Its address, next to a caller's in the large-request line below, places the caller in the build's
// ELF: caller - anchor + the anchor's ELF address.
[[gnu::noinline]] static void StagingRequestAnchor() {}

StagingBufferRef StagingBufferPool::Request(size_t size, MemoryUsage usage, bool deferred) {
    // Requests of 64 MiB and more need that much contiguous memory in the shared pool: name the
    // caller once per size (OoT on a standard PS5: a 288 MiB download was refused, then the session
    // crashed). At most 64 sizes are named.
    if (size >= (size_t{64} << 20)) {
        static std::mutex named_mutex;
        static std::set<size_t> named_sizes;
        const std::lock_guard named_lock{named_mutex};
        if (named_sizes.size() < 64 && named_sizes.insert(size >> 20).second) {
            std::fprintf(stderr, "EDEN_STAGING_LARGE size=%zuMiB usage=%u deferred=%d caller=%p anchor=%p\n",
                         size >> 20, unsigned(usage), int(deferred), __builtin_return_address(0),
                         reinterpret_cast<void*>(&StagingRequestAnchor));
        }
    }
    const auto lock = LockSharedPool();
    if (!deferred && usage == MemoryUsage::Upload && size <= stream_ring.RegionSize()) {
        return GetStreamBuffer(size);
    }
    return GetStagingBuffer(size, usage, deferred);
}

void StagingBufferPool::ExtendTick(u64 from_tick) noexcept {
    if (!VideoCore::PortSwitches::StreamExtendTick() || Now() <= from_tick) {
        return;
    }
    const auto lock = LockSharedPool();
    const u64 now = Now();
    stream_ring.ExtendTick(from_tick, now);
    for (StagingBuffers& level : upload_cache) {
        for (StagingBuffer& entry : level.entries) {
            if (!entry.retired && entry.tick >= from_tick && entry.tick < now) {
                entry.tick = now;
            }
        }
    }
}

void StagingBufferPool::FreeDeferred(StagingBufferRef& ref) noexcept {
    const auto lock = LockSharedPool();
    StagingBuffers& cache_level = GetCache(ref.usage)[ref.log2_level];
    const bool retired = cache_level.RetireDeferred(ref.index, Now());
    ASSERT(retired);
    // EDEN_STAGING_KEEP_FRAMES: it was in use until now, however long ago it was handed out.
    if (auto& entries = cache_level.entries;
        !entries.empty() && entries.back().index == ref.index) {
        entries.back().last_use_frame = frame_count;
    }
}

void StagingBufferPool::ReleaseCompleted() {
    const auto idle = [this](const StagingBuffer& entry) {
        return IsFree(entry.tick);
    };
    for (StagingBuffersCache* const cache : {&device_local_cache, &upload_cache, &download_cache}) {
        for (StagingBuffers& level : *cache) {
            ::Eden::StagingBuffers::ReleaseFrom(level, idle);
        }
    }
}

void StagingBufferPool::TickFrame() {
    const auto lock = LockSharedPool();
    // The frame this call ends. A buffer handed out from here on belongs to the next one.
    const u64 ended_frame = frame_count++;
    const u64 keep_frames = StagingKeepFramesSwitch();
    current_delete_level = (current_delete_level + 1) % NUM_LEVELS;

    ReleaseCache(MemoryUsage::DeviceLocal);
    ReleaseCache(MemoryUsage::Upload);
    ReleaseCache(MemoryUsage::Download);
    if (::Eden::Performance::GraphicsMemoryIsShort()) {
        ReleaseCompleted();
        return;
    }
    // Large buffers (over 32 MiB) go as soon as the GPU is done with them. The console's one pool is
    // shared with the game's memory: kept for 64 frames, idle ones held 0.5-0.9 GB in Ocarina of
    // Time (uploads up to 288 MiB). Making one again costs less than the pool running out.
    constexpr size_t KeepMaxLog2 = 25;
    const auto idle = [this](const StagingBuffer& entry) {
        return IsFree(entry.tick);
    };
    for (StagingBuffersCache* const cache : {&device_local_cache, &upload_cache, &download_cache}) {
        for (size_t level = KeepMaxLog2 + 1; level < NUM_LEVELS; ++level) {
            if (!(*cache)[level].entries.empty()) {
                ::Eden::StagingBuffers::ReleaseFrom((*cache)[level], idle);
            }
        }
    }
    // EDEN_STAGING_KEEP_MIB (StagingKeepSwitch): the idle buffers the sweeps above left.
    const u64 keep_bytes = StagingKeepSwitch();
    if (keep_bytes == STAGING_KEEP_OFF) {
        return;
    }
    u64 idle_bytes = 0;
    for (StagingBuffersCache* const cache : {&device_local_cache, &upload_cache, &download_cache}) {
        for (const StagingBuffers& level : *cache) {
            for (const StagingBuffer& entry : level.entries) {
                if (IsFree(entry.tick)) {
                    idle_bytes += ::Eden::StagingBuffers::Holds(entry);
                }
            }
        }
    }
    if (idle_bytes <= keep_bytes) {
        return;
    }
    ::Eden::StagingBuffers::Released released;
    // EDEN_STAGING_KEEP_FRAMES (StagingKeepFramesSwitch): an idle buffer the last frames used
    // stays and still counts in the idle total, so the cap goes on to the older ones. `young`
    // is what the cap passed over for its age.
    ::Eden::StagingBuffers::Released young;
    const auto over = [this, &idle_bytes, &young, keep_bytes, keep_frames,
                       ended_frame](const StagingBuffer& entry) {
        if (idle_bytes <= keep_bytes || !IsFree(entry.tick)) {
            return false;
        }
        const u64 holds = ::Eden::StagingBuffers::Holds(entry);
        if (!::Eden::StagingBuffers::IdleLongEnough(ended_frame, entry.last_use_frame,
                                                    keep_frames)) {
            ++young.buffers;
            young.bytes += holds;
            return false;
        }
        idle_bytes -= (std::min)(idle_bytes, holds);
        return true;
    };
    for (size_t level = NUM_LEVELS; level-- > 0 && idle_bytes > keep_bytes;) {
        for (StagingBuffersCache* const cache :
             {&device_local_cache, &upload_cache, &download_cache}) {
            if (!(*cache)[level].entries.empty()) {
                released += ::Eden::StagingBuffers::ReleaseFrom((*cache)[level], over);
            }
        }
    }
    // The 1st, 2nd, 4th, 8th ... frame of this pool that let buffers go, with its totals so far.
    // The counters are members, not function statics: the buffer arena has two pools, and these
    // numbers must describe the pool that wrote the line.
    keep_total_bytes += released.bytes;
    const auto bytes_so_far = keep_total_bytes;
    const auto times = ++keep_frames_seen;
    // With the age rule a frame over the cap can let nothing go, and still counts in `times`:
    // the line then adds the age, what the rule kept this frame, and how many of those frames
    // let a buffer go and how many kept one.
    unsigned long long frames_released = 0;
    unsigned long long frames_kept = 0;
    if (keep_frames != 0) {
        const unsigned long long went = released.buffers != 0 ? 1 : 0;
        const unsigned long long stayed = young.buffers != 0 ? 1 : 0;
        keep_frames_released += went;
        keep_frames_kept += stayed;
        frames_released = keep_frames_released;
        frames_kept = keep_frames_kept;
    }
    if ((times & (times - 1)) == 0) {
        char age_note[192] = ""; // 162 bytes with every number at its longest
        if (keep_frames != 0) {
            std::snprintf(age_note, sizeof(age_note),
                          " age=%lluframes kept=%zu buffers %lluKiB "
                          "(released in %llu frames, kept in %llu)",
                          static_cast<unsigned long long>(keep_frames), young.buffers,
                          static_cast<unsigned long long>(young.bytes >> 10), frames_released,
                          frames_kept);
        }
        std::fprintf(stderr,
                     "EDEN_STAGING_KEEP cap=%lluMiB released=%zu buffers %lluKiB this frame "
                     "(%llu frames, %lluMiB so far)%s\n",
                     static_cast<unsigned long long>(keep_bytes >> 20), released.buffers,
                     static_cast<unsigned long long>(released.bytes >> 10),
                     static_cast<unsigned long long>(times),
                     static_cast<unsigned long long>(bytes_so_far >> 20), age_note);
    }
}

template <typename F>
auto StagingBufferPool::WithRegionFree(F&& f) const {
    if (!clock) {
        const u64 gpu_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
        return f([gpu_tick](u64 tick) { return gpu_tick >= tick; });
    }
    return f([this](u64 tick) { return IsFree(tick); });
}

StagingBufferRef StagingBufferPool::GetStreamBuffer(size_t size) {
    std::optional<size_t> offset;
    if (VideoCore::PortSwitches::StreamFast()) [[likely]] {
        offset = stream_ring.TryAllocateFast(size);
    }
    if (!offset) {
        offset = WithRegionFree(
            [&](const auto& is_free) { return stream_ring.Allocate(size, Now(), is_free); });
    }
    if (!offset) {
        // Avoid waiting for the previous usages to be free
        return GetStagingBuffer(size, MemoryUsage::Upload);
    }
    const auto [epoch0, epoch1] = stream_ring.RegionEpochs(*offset, size);
    return StagingBufferRef{
        .buffer = *stream_buffer,
        .device_address = stream_buffer_address,
        .offset = static_cast<VkDeviceSize>(*offset),
        .mapped_span = stream_pointer.subspan(*offset, size),
        .usage{},
        .log2_level{},
        .index{},
        .stream_epoch0 = epoch0,
        .stream_epoch1 = epoch1,
    };
}

StagingBufferRef StagingBufferPool::GetStagingBuffer(size_t size, MemoryUsage usage,
                                                     bool deferred) {
    if (const std::optional<StagingBufferRef> ref = TryGetReservedBuffer(size, usage, deferred)) {
        return *ref;
    }
    return CreateStagingBuffer(size, usage, deferred);
}

std::optional<StagingBufferRef> StagingBufferPool::TryGetReservedBuffer(size_t size,
                                                                        MemoryUsage usage,
                                                                        bool deferred) {
    StagingBuffers& cache_level = GetCache(usage)[Common::Log2Ceil(size)];

    const auto is_free = [this, size](const StagingBuffer& entry) {
        return IsFree(entry.tick) &&
               ::Eden::StagingBuffers::Holds(entry) >= size;
    };
    auto& entries = cache_level.entries;
    const auto hint_it = entries.begin() + cache_level.iterate_index;
    auto it = std::find_if(entries.begin() + cache_level.iterate_index, entries.end(), is_free);
    if (it == entries.end()) {
        it = std::find_if(entries.begin(), hint_it, is_free);
        if (it == hint_it) {
            return std::nullopt;
        }
    }
    const size_t position = static_cast<size_t>(std::distance(entries.begin(), it));
    const StagingBufferRef ref = it->Ref();
    it->last_use_frame = frame_count; // EDEN_STAGING_KEEP_FRAMES; the deferred entry carries it
    if (!deferred) {
        cache_level.iterate_index = position + 1;
        it->tick = Now();
        return ref;
    }
    // The last entry takes its place, so the next lookup starts there.
    cache_level.iterate_index = position;
    cache_level.deferred.emplace(it->index, std::move(*it));
    if (it != entries.end() - 1) {
        *it = std::move(entries.back());
    }
    entries.pop_back();
    return ref;
}

StagingBufferRef StagingBufferPool::CreateStagingBuffer(size_t size, MemoryUsage usage, bool deferred) {
    if (static unsigned rows{}; size >= (64ULL << 20) && rows++ < 96) {
        for (unsigned kind = 0; kind < 3; ++kind) {
            auto& cache = kind == 0 ? device_local_cache : kind == 1 ? upload_cache : download_cache;
            size_t count = 0, pinned = 0, busy = 0, free = 0;
            unsigned long long bytes = 0;
            for (const auto& level : cache) {
                pinned += level.deferred.size();
                for (const auto& entry : level.entries) {
                    ++count;
                    bytes += ::Eden::StagingBuffers::Holds(entry);
                    if (IsFree(entry.tick)) ++free;
                    else ++busy;
                }
            }
            std::fprintf(stderr, "MKW_STAGING_MISS asked=%zu usage=%u deferred=%d kind=%u count=%zu bytes=%llu pinned=%zu busy=%zu free=%zu tick=%llu completed=%llu\n",
                         size, unsigned(usage), int(deferred), kind, count, bytes, pinned, busy, free,
                         static_cast<unsigned long long>(scheduler.CurrentTick()),
                         static_cast<unsigned long long>(scheduler.GetMasterSemaphore().KnownGpuTick()));
        }
    }

    const VideoCommon::StutterTrace::SiteScope site{VideoCommon::StutterTrace::Site::StagingCreate};
    auto const log2_size = Common::Log2Ceil<u32>(u32(size));
    const bool exact = ::Eden::StagingBuffers::Exact(size, usage != MemoryUsage::DeviceLocal);
    const VkDeviceSize made = ::Eden::StagingBuffers::Size(size, log2_size, exact);
    if (exact) {
        // Kept buffers of this power of two too small for the transfer go before it is made.
        ::Eden::StagingBuffers::ReleaseFrom(GetCache(usage)[log2_size], [this, size](const StagingBuffer& entry) {
            return IsFree(entry.tick) &&
                   ::Eden::StagingBuffers::Holds(entry) < size;
        });
    }
    VkBufferCreateInfo buffer_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = made,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, // mesh emulation dispatch and draw arguments
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    vk::Buffer buffer = memory_allocator.TryCreateBuffer(buffer_ci, usage);
    if (!buffer) {
        // No memory left for it (#262: Mario Kart World on an 8 GB laptop with Intel UHD, a
        // 128 MiB upload). Free the idle staging buffers and try again, then wait for the GPU.
        ReleaseIdleBuffers();
        buffer = memory_allocator.TryCreateBuffer(buffer_ci, usage);
        if (!buffer) {
            ReleaseMemoryLocked();
            buffer = memory_allocator.TryCreateBuffer(buffer_ci, usage);
        }
    }
    if (!buffer) {
        static std::atomic<u32> logged{};
        const u32 failures = logged.fetch_add(1, std::memory_order_relaxed);
        if (failures == 0) {
            LogMemoryTrace(device);
        }
        // The stream buffer at its cursor, without wrapping (StreamRing::TakeAtCursor).
        const std::optional<size_t> offset =
            usage != MemoryUsage::Upload || deferred
                ? std::nullopt
                : WithRegionFree([&](const auto& is_free) {
                      return stream_ring.TakeAtCursor(size, is_free);
                  });
        if (!offset) {
            LOG_CRITICAL(Render_Vulkan, "No memory for a {} byte staging buffer (usage {})", size,
                         static_cast<u32>(usage));
            throw vk::Exception(VK_ERROR_OUT_OF_DEVICE_MEMORY);
        }
        if (failures < 32) {
            LOG_ERROR(Render_Vulkan,
                      "No memory for a {} byte upload buffer; using the stream buffer", size);
        }
        return StagingBufferRef{
            .buffer = *stream_buffer,
            .device_address = stream_buffer_address,
            .offset = static_cast<VkDeviceSize>(*offset),
            .mapped_span = stream_pointer.subspan(*offset, size),
            .usage{},
            .log2_level{},
            .index{},
        };
    }
    // A large buffer smaller than the power of two: the 1st, 2nd, 4th, 8th ... in the log.
    if (exact && made >= (VkDeviceSize{64} << 20) && made < (VkDeviceSize{1} << log2_size)) {
        static std::atomic<unsigned long long> large{0};
        const auto times = large.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((times & (times - 1)) == 0) {
            std::fprintf(stderr, "EDEN_STAGING_EXACT %llu MiB made for a transfer of %llu MiB, not the %llu MiB of the "
                         "next power of two (%llu so far)\n",
                         static_cast<unsigned long long>(made >> 20), static_cast<unsigned long long>(size >> 20),
                         static_cast<unsigned long long>((VkDeviceSize{1} << log2_size) >> 20), times);
        }
    }
    VideoCommon::Nx2Profile::Add(VideoCommon::Nx2Profile::Counter::StagingCreates, 1);
    if (device.NamesObjects()) {
        ++buffer_index;
        buffer.SetObjectNameEXT(fmt::format("Staging Buffer {}", buffer_index).c_str());
    }
    const std::span<u8> mapped_span = buffer.Mapped();
    const VkDeviceAddress buffer_address =
        device.IsBufferDeviceAddressSupported()
            ? device.GetLogical().GetBufferDeviceAddress(*buffer)
            : VkDeviceAddress{};
    StagingBuffer entry{
        .buffer = std::move(buffer),
        .device_address = buffer_address,
        .mapped_span = mapped_span,
        .size = made,
        .usage = usage,
        .log2_level = log2_size,
        .index = unique_ids++,
        .tick = Now(),
        .last_use_frame = frame_count,
    };
    const StagingBufferRef ref = entry.Ref();
    StagingBuffers& cache_level = GetCache(usage)[log2_size];
    if (deferred) {
        cache_level.deferred.emplace(entry.index, std::move(entry));
    } else {
        cache_level.entries.push_back(std::move(entry));
    }
    return ref;
}

StagingBufferPool::StagingBuffersCache& StagingBufferPool::GetCache(MemoryUsage usage) {
    switch (usage) {
    case MemoryUsage::DeviceLocal:
        return device_local_cache;
    case MemoryUsage::Upload:
        return upload_cache;
    case MemoryUsage::Download:
        return download_cache;
    default:
        ASSERT_MSG(false, "Invalid memory usage={}", usage);
        return upload_cache;
    }
}

u64 StagingBufferPool::CachedBytes(MemoryUsage usage) {
    const auto lock = LockSharedPool();
    u64 bytes{};
    const StagingBuffersCache& cache = GetCache(usage);
    for (size_t level = 0; level < NUM_LEVELS; ++level) {
        // Exact buffers hold what they were made with, not their bucket's power of two; deferred
        // entries are made and allocated already.
        for (const StagingBuffer& entry : cache[level].entries) {
            bytes += ::Eden::StagingBuffers::Holds(entry);
        }
        for (const auto& deferred : cache[level].deferred) {
            bytes += ::Eden::StagingBuffers::Holds(deferred.second);
        }
    }
    return bytes;
}

void StagingBufferPool::ReleaseMemory() {
    const auto lock = LockSharedPool();
    ReleaseMemoryLocked();
}

void StagingBufferPool::ReleaseMemoryLocked() {
    // Waits for the submitted ticks only (#1993). This runs while a draw or dispatch is set up,
    // and a submit would leave its earlier bindings in the submitted command buffer. Buffers
    // handed out in the open tick stay busy, as they may feed commands not recorded yet.
    scheduler.GetMasterSemaphore().Wait(scheduler.CurrentTick() - 1);
    ReleaseIdleBuffers();
}

void StagingBufferPool::ReleaseIdleBuffers() {
    const auto is_free = [this](u64 tick) { return IsFree(tick); };
    for (StagingBuffersCache* const cache : {&device_local_cache, &upload_cache, &download_cache}) {
        for (StagingBuffers& staging : *cache) {
            staging.ReapRetired(is_free);
            std::erase_if(staging.entries, [&is_free](const StagingBuffer& entry) {
                return is_free(entry.tick);
            });
            staging.delete_index = 0;
            staging.iterate_index = 0;
        }
    }
}

void StagingBufferPool::ReleaseCache(MemoryUsage usage) {
    ReleaseLevel(GetCache(usage), current_delete_level);
}

void StagingBufferPool::ReleaseLevel(StagingBuffersCache& cache, size_t log2) {
    constexpr size_t deletions_per_tick = 16;
    auto& staging = cache[log2];
    staging.ReapRetired([this](u64 tick) { return IsFree(tick); });
    auto& entries = staging.entries;
    const size_t old_size = entries.size();

    // Keep two idle upload buffers per level up to 32 MiB (under 128 MiB in all). Each level is
    // swept every 64 frames, so after a pause each upload over 8 MiB (past the stream buffer's
    // regions) got a new dedicated allocation, written to for the first time (16 MiB on an
    // RTX 4080, idle system: 0.4 ms to create, 1.2 ms more for the first write).
    constexpr size_t KeepMaxLog2 = 25;
    constexpr size_t KeepPerLevel = 2;
    if (&cache == &upload_cache && log2 <= KeepMaxLog2) {
        size_t idle = 0;
        std::erase_if(entries, [this, &idle](const StagingBuffer& entry) {
            return IsFree(entry.tick) && ++idle > KeepPerLevel;
        });
        staging.delete_index = 0;
        if (staging.iterate_index > entries.size()) {
            staging.iterate_index = 0;
        }
        return;
    }

    const auto is_deletable = [this](const StagingBuffer& entry) {
        return IsFree(entry.tick);
    };
    // Deferred checkouts take entries out of the vector since the last sweep.
    const size_t begin_offset = (std::min)(staging.delete_index, old_size);
    const size_t end_offset = (std::min)(begin_offset + deletions_per_tick, old_size);
    const auto begin = entries.begin() + begin_offset;
    const auto end = entries.begin() + end_offset;
    entries.erase(std::remove_if(begin, end, is_deletable), end);

    const size_t new_size = entries.size();
    staging.delete_index += deletions_per_tick;
    if (staging.delete_index >= new_size) {
        staging.delete_index = 0;
    }
    if (staging.iterate_index > new_size) {
        staging.iterate_index = 0;
    }
}

} // namespace Vulkan
