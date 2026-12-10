// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <array>
#include <bit>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <dxgi1_4.h>
#endif

#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/common_types.h"
#include "common/literals.h"
#include "common/logging.h"
#include "common/memory_detect.h"
#include <ranges>
#include "video_core/eden_recovery.h"
#include "video_core/huge_image_failures.h"
#include "video_core/vulkan_common/unbacked_fallback.h"
#include "video_core/vulkan_common/vma.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "performance.h"
namespace Common { void GuestMemoryUsage(std::size_t* span, std::size_t* held) noexcept; }
extern "C" std::size_t eden_heap_committed(void);
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include "video_core/gpu_logging/gpu_logging.h"
#include "common/settings.h"

namespace Vulkan {
namespace {

/// Images alive right now that the allocator admitted over the dense limit, so the share of free
/// memory they may take is one allowance for all of them rather than one each.
std::atomic<u64> admitted_image_bytes{};

/// Marked on an admitted image's allocation, so freeing it returns its bytes to the share. Images
/// are destroyed by their own wrapper, not by a MemoryCommit.
void* const admitted_image_marker = &admitted_image_bytes;

// (EglantinePS5) EDEN_VMA_OWNER_TAGS=1 (unset: off): each allocation made here gets a VMA name for
// its owner class, and LogMemoryTrace adds a line that sums VMA's detailed map by type, name and
// usage flags. Off, no name is set and the map is not built.
bool VmaOwnerTags() noexcept {
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_VMA_OWNER_TAGS");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

void TagAllocation(VmaAllocator allocator, VmaAllocation allocation, const char* name) noexcept {
    if (VmaOwnerTags() && allocation != VK_NULL_HANDLE) {
        vmaSetAllocationName(allocator, allocation, name);
    }
}

const char* ImageOwnerTag(VkImageUsageFlags usage) noexcept {
    if ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
        return "image-depth";
    }
    if ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0) {
        return "image-color-target";
    }
    if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) {
        return "image-storage";
    }
    return "image-sampled";
}

const char* BufferOwnerTag(MemoryUsage usage) noexcept {
    switch (usage) {
    case MemoryUsage::DeviceLocal:
        return "buffer-device";
    case MemoryUsage::Upload:
        return "buffer-upload";
    case MemoryUsage::Download:
        return "buffer-download";
    case MemoryUsage::Stream:
        return "buffer-stream";
    }
    return "buffer";
}

/// The text of a string field of one allocation object of VMA's detailed map, or nothing.
std::string_view OwnerMapString(std::string_view object, std::string_view key) noexcept {
    size_t at = object.find(key);
    if (at == std::string_view::npos) {
        return {};
    }
    at = object.find('"', at + key.size());
    if (at == std::string_view::npos) {
        return {};
    }
    const size_t end = object.find('"', at + 1);
    if (end == std::string_view::npos) {
        return {};
    }
    return object.substr(at + 1, end - at - 1);
}

/// The value of a number field of one allocation object of VMA's detailed map, or 0.
u64 OwnerMapNumber(std::string_view object, std::string_view key) noexcept {
    size_t at = object.find(key);
    if (at == std::string_view::npos) {
        return 0;
    }
    at += key.size();
    while (at < object.size() && (object[at] == ':' || object[at] == ' ')) {
        ++at;
    }
    u64 value{};
    while (at < object.size() && object[at] >= '0' && object[at] <= '9') {
        value = value * 10 + static_cast<u64>(object[at] - '0');
        ++at;
    }
    return value;
}

/// EDEN_VMA_OWNER_TAGS: one line with the bytes of each (type, name, usage flags) of the map.
void LogOwnerTrace(VmaAllocator allocator) {
    char* json = nullptr;
    vmaBuildStatsString(allocator, &json, VK_TRUE);
    if (json == nullptr) {
        return;
    }
    struct Owner {
        u64 count{};
        u64 bytes{};
    };
    std::map<std::string, Owner> owners;
    const std::string_view text{json};
    constexpr std::string_view type_key{"\"Type\""};
    for (size_t at = text.find(type_key); at != std::string_view::npos;
         at = text.find(type_key, at + type_key.size())) {
        const size_t end = text.find('}', at);
        const std::string_view object =
            text.substr(at, end == std::string_view::npos ? end : end - at);
        const std::string_view type = OwnerMapString(object.substr(type_key.size()), ":");
        const std::string_view name = OwnerMapString(object, "\"Name\"");
        const u64 usage = OwnerMapNumber(object, "\"Usage\"");
        Owner& owner = owners[fmt::format("{} {} usage {:#x}", type,
                                          name.empty() ? std::string_view{"untagged"} : name,
                                          usage)];
        ++owner.count;
        owner.bytes += OwnerMapNumber(object, "\"Size\"");
    }
    vmaFreeStatsString(allocator, json);
    std::vector<std::pair<u64, std::string>> sorted;
    sorted.reserve(owners.size());
    for (const auto& [key, owner] : owners) {
        sorted.emplace_back(owner.bytes,
                            fmt::format("{}: {} allocs {} KiB", key, owner.count, owner.bytes >> 10));
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    constexpr size_t MaxOwners = 32;
    std::string line;
    for (size_t i = 0; i < sorted.size() && i < MaxOwners; ++i) {
        line += i == 0 ? "" : "; ";
        line += sorted[i].second;
    }
    LOG_INFO(Render_Vulkan, "Memory trace: owners ({} of {}) {}",
             (std::min)(sorted.size(), MaxOwners), sorted.size(), line);
}

} // Anonymous namespace

void* AdmittedImageMarker() noexcept {
    return admitted_image_marker;
}

void NoteAdmittedImage(VmaAllocator allocator, VmaAllocation allocation) noexcept {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator, allocation, &info);
    admitted_image_bytes.fetch_add(info.size, std::memory_order_relaxed);
}

void NoteImageFreed(VmaAllocator allocator, VmaAllocation allocation) noexcept {
    // Nothing admitted: no query on the way of every image the cache destroys.
    if (admitted_image_bytes.load(std::memory_order_relaxed) == 0) {
        return;
    }
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator, allocation, &info);
    if (info.pUserData == admitted_image_marker) {
        admitted_image_bytes.fetch_sub(info.size, std::memory_order_relaxed);
    }
}

namespace {

// Helpers translating MemoryUsage to flags/usage

    [[maybe_unused]] VkMemoryPropertyFlags MemoryUsagePropertyFlags(MemoryUsage usage) {
        switch (usage) {
            case MemoryUsage::DeviceLocal:
                return VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            case MemoryUsage::Upload:
                return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            case MemoryUsage::Download:
                return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            case MemoryUsage::Stream:
                return VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        }
        ASSERT_MSG(false, "Invalid memory usage={}", usage);
        return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }

    [[nodiscard]] VkMemoryPropertyFlags MemoryUsagePreferredVmaFlags(MemoryUsage usage) {
        if (usage == MemoryUsage::Download) {
            return VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        }
        return usage != MemoryUsage::DeviceLocal ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                    : VkMemoryPropertyFlagBits{};
    }

    [[nodiscard]] VmaAllocationCreateFlags MemoryUsageVmaFlags(MemoryUsage usage) {
        switch (usage) {
            case MemoryUsage::Upload:
            case MemoryUsage::Stream:
                return VMA_ALLOCATION_CREATE_MAPPED_BIT |
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
            case MemoryUsage::Download:
                return VMA_ALLOCATION_CREATE_MAPPED_BIT |
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
            case MemoryUsage::DeviceLocal:
                return {};
        }
        return {};
    }

    [[nodiscard]] VmaMemoryUsage MemoryUsageVma(MemoryUsage usage) {
        switch (usage) {
            case MemoryUsage::DeviceLocal:
            case MemoryUsage::Stream:
                return VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            case MemoryUsage::Upload:
            case MemoryUsage::Download:
                return VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        }
        return VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }
} // namespace

//MemoryCommit is now VMA-backed
MemoryCommit::MemoryCommit(VmaAllocator alloc, VmaAllocation a,
                            const VmaAllocationInfo &info) noexcept
        : allocator{alloc}, allocation{a}, memory{info.deviceMemory},
            offset{info.offset}, size{info.size}, mapped_ptr{info.pMappedData} {
    // Log GPU memory allocation
    if (GPU::Logging::IsActive() &&
        Settings::values.gpu_log_memory_tracking.GetValue()) {
        GPU::Logging::GPULogger::GetInstance().LogMemoryAllocation(
            reinterpret_cast<uintptr_t>(memory),
            static_cast<u64>(size),
            0  // Memory property flags (not easily available from VMA)
        );
    }
}

MemoryCommit::~MemoryCommit() { Release(); }

MemoryCommit::MemoryCommit(MemoryCommit &&rhs) noexcept
        : allocator{std::exchange(rhs.allocator, nullptr)},
            allocation{std::exchange(rhs.allocation, nullptr)},
            memory{std::exchange(rhs.memory, VK_NULL_HANDLE)},
            offset{std::exchange(rhs.offset, 0)},
            size{std::exchange(rhs.size, 0)},
            mapped_ptr{std::exchange(rhs.mapped_ptr, nullptr)} {}

MemoryCommit &MemoryCommit::operator=(MemoryCommit &&rhs) noexcept {
    if (this != &rhs) {
        Release();
        allocator = std::exchange(rhs.allocator, nullptr);
        allocation = std::exchange(rhs.allocation, nullptr);
        memory = std::exchange(rhs.memory, VK_NULL_HANDLE);
        offset = std::exchange(rhs.offset, 0);
        size = std::exchange(rhs.size, 0);
        mapped_ptr = std::exchange(rhs.mapped_ptr, nullptr);
    }
    return *this;
}

std::span<u8> MemoryCommit::Map()
{
    if (!allocation) return {};
    if (!mapped_ptr) {
        if (vmaMapMemory(allocator, allocation, &mapped_ptr) != VK_SUCCESS) return {};
    }
    const size_t n = static_cast<size_t>(std::min<VkDeviceSize>(size,
                                                                (std::numeric_limits<size_t>::max)()));
    return std::span<u8>{static_cast<u8 *>(mapped_ptr), n};
}

std::span<const u8> MemoryCommit::Map() const
{
    if (!allocation) return {};
    if (!mapped_ptr) {
        void *p = nullptr;
        if (vmaMapMemory(allocator, allocation, &p) != VK_SUCCESS) return {};
        const_cast<MemoryCommit *>(this)->mapped_ptr = p;
    }
    const size_t n = static_cast<size_t>(std::min<VkDeviceSize>(size,
                                                                (std::numeric_limits<size_t>::max)()));
    return std::span<const u8>{static_cast<const u8 *>(mapped_ptr), n};
}

void MemoryCommit::Unmap()
{
    if (allocation && mapped_ptr) {
        vmaUnmapMemory(allocator, allocation);
        mapped_ptr = nullptr;
    }
}

void MemoryCommit::Release() {
    if (allocation && allocator) {
        // Log GPU memory deallocation
        if (GPU::Logging::IsActive() &&
            Settings::values.gpu_log_memory_tracking.GetValue() &&
            memory != VK_NULL_HANDLE) {
            GPU::Logging::GPULogger::GetInstance().LogMemoryDeallocation(
                reinterpret_cast<uintptr_t>(memory)
            );
        }

        if (mapped_ptr) {
            vmaUnmapMemory(allocator, allocation);
            mapped_ptr = nullptr;
        }
        vmaFreeMemory(allocator, allocation);
    }
    allocation = nullptr;
    allocator = nullptr;
    memory = VK_NULL_HANDLE;
    offset = 0;
    size = 0;
}

namespace {
std::mutex vma_probe_mutex;
VmaAllocator vma_probe_allocator{};
void EdenVmaSnapshot(VmaAllocator allocator, unsigned tag) {
    char* json = nullptr;
    vmaBuildStatsString(allocator, &json, VK_TRUE);
    if (!json) return;
    char path[192];
    std::snprintf(path, sizeof(path), "/data/eglantineps5/logs/mkw-vma-%d-%u.json", getpid(), tag);
    const auto bytes = std::strlen(json);
    bool written = false;
    if (bytes <= (8U << 20)) {
        if (FILE* file = std::fopen(path, "w")) {
            written = std::fwrite(json, 1, bytes, file) == bytes;
            std::fclose(file);
        }
    }
    std::fprintf(stderr, "MKW_VMA_MAP tag=%u bytes=%zu written=%u\n", tag, bytes, unsigned(written));
    vmaFreeStatsString(allocator, json);
}
}
extern "C" void eden_vma_probe(unsigned seconds) {
    std::lock_guard lock{vma_probe_mutex};
    if (vma_probe_allocator) EdenVmaSnapshot(vma_probe_allocator, 100000 + seconds);
}
MemoryAllocator::MemoryAllocator(const Device &device_)
        : device{device_}, allocator{device.GetAllocator()},
            properties{device_.GetPhysical().GetMemoryProperties().memoryProperties},
            buffer_image_granularity{
                    device_.GetPhysical().GetProperties().limits.bufferImageGranularity} {

    { std::lock_guard lock{vma_probe_mutex}; vma_probe_allocator = allocator; }
    // Preserve the previous "RenderDoc small heap" trimming behavior that we had in original vma minus the heap bug
    if (device.HasDebuggingToolAttached())
    {
        using namespace Common::Literals;
        ForEachDeviceLocalHostVisibleHeap(device, [this](size_t heap_idx, VkMemoryHeap &heap) {
            if (heap.size <= 256_MiB) {
                for (u32 t = 0; t < properties.memoryTypeCount; ++t) {
                    if (properties.memoryTypes[t].heapIndex == heap_idx) {
                        valid_memory_types &= ~(1u << t);
                    }
                }
            }
        });
    }
}

MemoryAllocator::~MemoryAllocator() {
    std::lock_guard lock{vma_probe_mutex};
    if (vma_probe_allocator == allocator) vma_probe_allocator = nullptr;
    for (auto pool : temporary_pools) if (pool) vmaDestroyPool(allocator, pool);
}

#if defined(__PROSPERO__) // PS5
namespace {
// The retry lives in video_core/eden_recovery.cpp: the wrapper's own device calls (a descriptor
// pool) use the same one.
template <typename Allocate>
VkResult RetryAfterRecovery(VkResult result, u64 bytes, Eden::Recovery::Site site,
                            Allocate&& allocate) {
    return Eden::Recovery::Retry(result, bytes, site,
                                 [&] { return static_cast<VkResult>(allocate()); });
}
} // namespace
#endif // PS5

vk::Image MemoryAllocator::CreateImage(const VkImageCreateInfo &ci, bool dedicated) const
{
    vk::Image image;
    vk::Check(AllocateImage(ci, dedicated, false, image));
    return image;
}

vk::Image MemoryAllocator::TryCreateImage(const VkImageCreateInfo &ci, bool dedicated) const {
    vk::Image image;
    const VkResult result = AllocateImage(ci, dedicated, true, image);
    if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY && result != VK_ERROR_OUT_OF_HOST_MEMORY) {
        vk::Check(result);
    }
    return image;
}

namespace {

/// What the allocator needs to place an image over the dense limit: the largest allocation the
/// device accepts, how much of the heap is free, and whether the two memories are the same one.
LargeImageAdmission MakeLargeImageAdmission(const Device& device, u64 texels, u64 bytes) {
    LargeImageAdmission admission{};
    admission.texels = texels;
    admission.bytes = bytes;
    admission.max_allocation_size = device.GetMaxMemoryAllocationSize();
    admission.unified_memory = device.IsIntegrated();
    admission.sparse_residency = device.IsSparseResidencyImage2DSupported();
    const u64 budget = device.GetDeviceMemoryBudget();
    if (budget != 0) {
        const u64 usage = device.GetDeviceMemoryUsage();
        admission.free_bytes = budget > usage ? budget - usage : 0;
    } else {
        admission.free_bytes = device.GetDeviceLocalHeapSize();
    }
    return admission;
}

} // Anonymous namespace

VkResult MemoryAllocator::AllocateImage(const VkImageCreateInfo &ci, bool dedicated, bool may_fail,
                                        vk::Image &image) const {
    const VmaAllocationCreateInfo alloc_ci = {
            // Best fit: images freed by the thousand leave holes in the blocks, which new ones
            // should fill before VMA takes another block.
            .flags = static_cast<VmaAllocationCreateFlags>(VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT |
                                                           VMA_ALLOCATION_CREATE_STRATEGY_MIN_MEMORY_BIT) |
                     (dedicated ? VmaAllocationCreateFlags{VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT}
                               : VmaAllocationCreateFlags{0}),
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
            .requiredFlags = 0,
            .preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            .memoryTypeBits = 0,
            .pool = VK_NULL_HANDLE,
            .pUserData = nullptr,
            .priority = 0.f,
    };

    VkImage handle{};
    VmaAllocation allocation{};
    VmaAllocationInfo alloc_info{};
    const u64 texels = u64{ci.extent.width} * ci.extent.height * ci.extent.depth * ci.arrayLayers;
    u64 bytes = 0;
    if (texels > MaxBackedImageTexels) {
        // Its memory size decides: an image the driver won't create is too large to back.
        const auto& dld = device.GetDispatchLoader();
        VkImage probe{};
        bytes = ~u64{0};
        if (dld.vkCreateImage(*device.GetLogical(), &ci, nullptr, &probe) == VK_SUCCESS) {
            bytes = device.GetLogical().GetImageMemoryRequirements(probe).size;
            dld.vkDestroyImage(*device.GetLogical(), probe, nullptr);
        }
    }
    // Only an image over the limit needs the device's limits and the heap's spare memory, and
    // reading the budget costs two driver queries per allocation.
    LargeImageAdmission admission{};
    if (IsTooLargeToBack(texels, bytes)) {
        admission = MakeLargeImageAdmission(device, texels, bytes);
        admission.admitted_bytes = admitted_image_bytes.load(std::memory_order_relaxed);
    } else {
        admission.texels = texels;
        admission.bytes = bytes;
    }
    const LargeImagePlan plan = AdmitLargeImage(admission);
    if (plan == LargeImagePlan::Admit) {
        static std::atomic<u32> admitted{};
        if (admitted.fetch_add(1, std::memory_order_relaxed) < 32) {
            LOG_WARNING(Render_Vulkan,
                        "Image {}x{}x{} ({} levels, {} layers, format {}): {} MiB is over the dense "
                        "limit, admitted from the heap's spare memory on a unified-memory device "
                        "({} of {} MiB admitted)",
                        ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                        ci.arrayLayers, static_cast<u32>(ci.format), bytes >> 20,
                        (admission.admitted_bytes + bytes) >> 20,
                        (admission.free_bytes / LargeImageFreeShare) >> 20);
        }
    }
    const bool huge = plan == LargeImagePlan::Reject;
    if (huge && may_fail) {
        static std::atomic<u32> rejected{};
        if (rejected.fetch_add(1, std::memory_order_relaxed) < 32) {
            LOG_WARNING(Render_Vulkan,
                        "Image {}x{}x{} ({} levels, {} layers, format {}) exceeds the dense "
                        "image limit; rejecting the allocation",
                        ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                        ci.arrayLayers, static_cast<u32>(ci.format));
        }
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VmaAllocationCreateInfo image_ci = alloc_ci;
    if (plan == LargeImagePlan::Admit) {
        image_ci.pUserData = AdmittedImageMarker();
    }
    VkResult result = huge ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                           : vmaCreateImage(allocator, &ci, &image_ci, &handle, &allocation, &alloc_info);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !huge) {
        std::function<bool()> reclaim;
        {
            std::scoped_lock lk{image_reclaim_mutex};
            reclaim = image_reclaim_callback;
        }
        if (reclaim && reclaim()) {
            result = vmaCreateImage(allocator, &ci, &image_ci, &handle, &allocation, &alloc_info);
        }
    }
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !huge) {
        // Over the device memory budget (Switch 2 titles fill 8 GB cards): let the driver page
        // it out rather than failing the draw and aborting.
        static std::atomic<u32> logged{};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 32) {
            LOG_WARNING(Render_Vulkan,
                        "Image {}x{}x{} ({} levels, {} layers, format {}) is over the memory "
                        "budget; allocating it anyway",
                        ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                        ci.arrayLayers, static_cast<u32>(ci.format));
        }
        pressure_events.fetch_add(1, std::memory_order_relaxed);
        VmaAllocationCreateInfo relaxed = image_ci;
        relaxed.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        result = vmaCreateImage(allocator, &ci, &relaxed, &handle, &allocation, &alloc_info);
#if defined(__PROSPERO__) // PS5
        // A huge image that failed does not ask for memory back: recovery does not create it (the
        // 12288x12288 D16 request failed after every retry), and the texture cache stops asking
        // until the pool has a block larger than it (EDEN_HUGE_IMAGE_FAIL_FAST,
        // video_core/huge_image_failures.h).
        const bool fail_fast =
            Eden::HugeImageFailFast::Enabled() &&
            Eden::HugeImageFailFast::IsHuge(ci.extent.width, ci.extent.height, ci.extent.depth,
                                            ci.arrayLayers);
        if (!fail_fast) {
            result = RetryAfterRecovery(result, texels * 4, Eden::Recovery::Site::Image, [&] {
                return vmaCreateImage(allocator, &ci, &relaxed, &handle, &allocation, &alloc_info);
            });
        }
#endif // PS5
    }
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !huge) {
        pressure_events.fetch_add(1, std::memory_order_relaxed);
    }
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !may_fail) {
        if (vk::Image sparse = CreateUnbackedImage(ci)) {
            LOG_WARNING(Render_Vulkan,
                        "Image {}x{}x{} ({} levels, {} layers, format {}) does not fit; using an "
                        "unbacked sparse image",
                        ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                        ci.arrayLayers, static_cast<u32>(ci.format));
            image = std::move(sparse);
            return VK_SUCCESS;
        }
    }
    if (result != VK_SUCCESS) {
        failed_images.fetch_add(1, std::memory_order_relaxed);
        static std::atomic<u32> failed_logged{};
        const u32 failed_count = failed_logged.fetch_add(1, std::memory_order_relaxed);
        if (failed_count == 0) {
            // What ran out: the device's heaps or the host's commit. Before the error line,
            // which is the one that reaches the log file when the session ends here.
            LogMemoryTrace(device);
        }
        if (failed_count < 32) {
            LOG_ERROR(Render_Vulkan, "Image {}x{}x{} ({} levels, {} layers, format {}) failed: {}",
                      ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                      ci.arrayLayers, static_cast<u32>(ci.format), static_cast<int>(result));
        }
        return result;
    }

    if (plan == LargeImagePlan::Admit) {
        NoteAdmittedImage(allocator, allocation);
    }
    TagAllocation(allocator, allocation, ImageOwnerTag(ci.usage));
    NoteHostPlacement(allocation, alloc_info.size, true);

    // Log GPU memory allocation for images
    if (GPU::Logging::IsActive() &&
        Settings::values.gpu_log_memory_tracking.GetValue()) {
        GPU::Logging::GPULogger::GetInstance().LogMemoryAllocation(
            reinterpret_cast<uintptr_t>(alloc_info.deviceMemory),
            static_cast<u64>(alloc_info.size),
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );
    }

    image = vk::Image(handle, ci.usage, *device.GetLogical(), allocator, allocation,
                      device.GetDispatchLoader());
    return VK_SUCCESS;
}

void MemoryAllocator::NoteHostPlacement(VmaAllocation allocation, VkDeviceSize size,
                                        bool is_image) const {
    // With the device heap over its budget, VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE does not fail:
    // it takes a memory type of the host heap instead, so none of the out-of-memory paths above
    // runs and the texture cache never hears of it. RTX 4050 Laptop (6 GB, ~4.75 GB budget) in
    // title 1's Castle Town: 288-424 MiB of images and buffers ended up in a host type with no
    // property flags and the frame rate halved (50-57 -> 20-26 fps), with "out of memory 0 MiB"
    // all along. On an integrated GPU every heap is the same memory.
    if (allocation == VK_NULL_HANDLE || device.IsIntegrated()) {
        return;
    }
    VkMemoryPropertyFlags flags{};
    vmaGetAllocationMemoryProperties(allocator, allocation, &flags);
    if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
        return;
    }
    const u64 total = spilled_bytes.fetch_add(size, std::memory_order_relaxed) + size;
    // Not a pressure event: each of those keeps 512 MiB more free, and counting spills as such
    // (one every 2 s) took the margin to 1.5 GiB while a scene loaded on that laptop and kept
    // the cache under the scene's working set for minutes (ASTC decodes 55/s -> 950/s). The
    // texture cache takes the bytes and sizes its answer to them (TextureCache::TickFrame).
    spill_pending.fetch_add(size, std::memory_order_relaxed);
    // The first ones, then at most one every 2 s.
    constexpr s64 Interval = std::chrono::nanoseconds{std::chrono::seconds{2}}.count();
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    bool log = spill_logged.fetch_add(1, std::memory_order_relaxed) < 32;
    if (!log) {
        s64 last = last_spill_log.load(std::memory_order_relaxed);
        log = now - last >= Interval &&
              last_spill_log.compare_exchange_strong(last, now, std::memory_order_relaxed);
    }
    if (log) {
        LOG_WARNING(Render_Vulkan,
                    "Device-local {} of {} KiB placed in host memory (device heap over budget; "
                    "{} MiB so far)",
                    is_image ? "image" : "buffer", size >> 10, total >> 20);
    }
}

vk::Image MemoryAllocator::CreateUnbackedImage(const VkImageCreateInfo &ci, bool aliased) const {
    if (ci.imageType != VK_IMAGE_TYPE_2D || !device.IsSparseResidencyImage2DSupported() ||
        (aliased && !device.IsSparseResidencyAliasedSupported())) {
        return vk::Image{};
    }
    const auto& dld = device.GetDispatchLoader();
    u32 sparse_formats{};
    dld.vkGetPhysicalDeviceSparseImageFormatProperties(device.GetPhysical(), ci.format, ci.imageType,
                                                       ci.samples, ci.usage, ci.tiling,
                                                       &sparse_formats, nullptr);
    if (sparse_formats == 0) {
        return {};
    }
    VkImageCreateInfo sparse_ci = ci;
    sparse_ci.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
    if (aliased) {
        sparse_ci.flags |= VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
    }
    VkImage sparse{};
    VkResult sparse_result = dld.vkCreateImage(*device.GetLogical(), &sparse_ci, nullptr, &sparse);
    if (sparse_result != VK_SUCCESS) {
        VkImageCreateInfo binding_only = ci;
        binding_only.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
        const VkResult second = dld.vkCreateImage(*device.GetLogical(), &binding_only, nullptr, &sparse);
        std::fprintf(stderr, "EDEN_SPARSE_IMAGE %ux%ux%u, %u layers, %u levels, format %d, usage 0x%x, flags 0x%x, tiling %d: "
                     "with residency %d, binding alone %d\n",
                     ci.extent.width, ci.extent.height, ci.extent.depth, ci.arrayLayers, ci.mipLevels, int(ci.format),
                     unsigned(ci.usage), unsigned(ci.flags), int(ci.tiling), int(sparse_result), int(second));
        if (second != VK_SUCCESS) {
            // Once: which smaller sizes does the driver accept? Each probe is made and destroyed at once.
            static std::atomic<bool> probed{false};
            if (!probed.exchange(true)) {
                for (u32 layers = ci.arrayLayers / 2; layers >= 1; layers /= 2) {
                    VkImageCreateInfo probe = sparse_ci;
                    probe.arrayLayers = layers;
                    VkImage probe_image{};
                    const VkResult probed_result =
                        dld.vkCreateImage(*device.GetLogical(), &probe, nullptr, &probe_image);
                    std::fprintf(stderr, "EDEN_SPARSE_PROBE %u layers: %d\n", layers, int(probed_result));
                    if (probed_result == VK_SUCCESS) {
                        dld.vkDestroyImage(*device.GetLogical(), probe_image, nullptr);
                    }
                    if (layers == 1) break;
                }
            }
            return vk::Image{};
        }
    }
    return vk::Image(sparse, ci.usage, *device.GetLogical(), allocator, VK_NULL_HANDLE, dld);
}

VmaAllocation MemoryAllocator::AllocateSparseMemory(const VkMemoryRequirements &requirements,
                                                   VkDeviceMemory &memory,
                                                   VkDeviceSize &offset) const {
    const VmaAllocationCreateInfo alloc_ci{
        .flags = 0,
        .usage = VMA_MEMORY_USAGE_UNKNOWN,
        .requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        .preferredFlags = 0,
        .memoryTypeBits = requirements.memoryTypeBits,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
        .priority = 0.f,
    };
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    // In a pool of their own (see Device::SeparatePool); anything over half a block, or a pool
    // allocation that fails, takes the default blocks.
    u32 memory_type{};
    if (requirements.size <= Device::SeparatePoolBlockSize / 2 &&
        vmaFindMemoryTypeIndex(allocator, requirements.memoryTypeBits, &alloc_ci, &memory_type) ==
            VK_SUCCESS) {
        if (const VmaPool pool =
                device.GetSeparatePool(Device::SeparatePool::SparsePages, memory_type)) {
            VmaAllocationCreateInfo pool_ci = alloc_ci;
            pool_ci.pool = pool;
            if (vmaAllocateMemory(allocator, &requirements, &pool_ci, &allocation, &info) ==
                VK_SUCCESS) {
                TagAllocation(allocator, allocation, "sparse-pages");
                memory = info.deviceMemory;
                offset = info.offset;
                return allocation;
            }
        }
    }
    if (vmaAllocateMemory(allocator, &requirements, &alloc_ci, &allocation, &info) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    TagAllocation(allocator, allocation, "sparse-pages");
    memory = info.deviceMemory;
    offset = info.offset;
    return allocation;
}

void MemoryAllocator::FreeSparseMemory(VmaAllocation allocation) const {
    if (allocation != VK_NULL_HANDLE) {
        vmaFreeMemory(allocator, allocation);
    }
}

bool MemoryAllocator::CreateBufferInSeparatePool(const VkBufferCreateInfo& ci,
                                                 const VmaAllocationCreateInfo& alloc_ci,
                                                 VkBuffer& handle, VmaAllocation& allocation,
                                                 VmaAllocationInfo& alloc_info) const {
    u32 memory_type{};
    {
        std::scoped_lock lk{buffer_type_mutex};
        const auto key = (u64{ci.usage} << 32) | ci.flags;
        if (const auto it = buffer_memory_types.find(key); it != buffer_memory_types.end()) {
            memory_type = it->second;
        } else if (vmaFindMemoryTypeIndexForBufferInfo(allocator, &ci, &alloc_ci, &memory_type) ==
                   VK_SUCCESS) {
            buffer_memory_types.emplace(key, memory_type);
        } else {
            return false;
        }
    }
    const VmaPool pool = device.GetSeparatePool(Device::SeparatePool::DeviceBuffers, memory_type);
    if (pool == VK_NULL_HANDLE) {
        return false;
    }
    VmaAllocationCreateInfo pool_ci = alloc_ci;
    pool_ci.pool = pool;
    pool_ci.memoryTypeBits = 0;
    if (vmaCreateBuffer(allocator, &ci, &pool_ci, &handle, &allocation, &alloc_info) != VK_SUCCESS) {
        return false;
    }
    const auto block_size = device.GetDeviceBufferPoolBlockSize();
    if (block_size == SmallDeviceBufferPoolBlockSize &&
        !FitsDeviceBufferPool(alloc_info.size, 0, block_size)) {
        vmaDestroyBuffer(allocator, handle, allocation);
        handle = {};
        allocation = {};
        alloc_info = {};
        return false;
    }
    return true;
}

vk::Buffer MemoryAllocator::CreateBuffer(const VkBufferCreateInfo &ci, MemoryUsage usage) const {
    vk::Buffer buffer;
    vk::Check(AllocateBuffer(ci, usage, 0, buffer));
    return buffer;
}

vk::Buffer MemoryAllocator::TryCreateBuffer(const VkBufferCreateInfo &ci, MemoryUsage usage) const {
    vk::Buffer buffer;
    const VkResult result = AllocateBuffer(ci, usage, 0, buffer);
    if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY && result != VK_ERROR_OUT_OF_HOST_MEMORY) {
        vk::Check(result);
    }
    return buffer;
}

VkResult MemoryAllocator::AllocateBuffer(const VkBufferCreateInfo &ci, MemoryUsage usage,
                                         VkDeviceSize min_alignment, vk::Buffer &buffer) const {
    // MESA will do memcpy() if not marked as host cached, so just force mark it for most buffers
    auto const anv_flags = (usage == MemoryUsage::Stream
        && device.GetDriverID() == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
        ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0;
    const VmaAllocationCreateInfo alloc_ci = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | MemoryUsageVmaFlags(usage),
        .usage = MemoryUsageVma(usage),
        .requiredFlags = 0,
        .preferredFlags = MemoryUsagePreferredVmaFlags(usage) | anv_flags,
        .memoryTypeBits = usage == MemoryUsage::Stream ? 0u : valid_memory_types,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
        .priority = 0.f,
    };

    VkBuffer handle{};
    VmaAllocationInfo alloc_info{};
    VmaAllocation allocation{};
    VkMemoryPropertyFlags property_flags{};

    const bool aligned = min_alignment > 1;
    const auto create = [&](const VmaAllocationCreateInfo& create_ci) {
        return aligned ? vmaCreateBufferWithAlignment(allocator, &ci, &create_ci, min_alignment,
                                                      &handle, &allocation, &alloc_info)
                       : vmaCreateBuffer(allocator, &ci, &create_ci, &handle, &allocation,
                                         &alloc_info);
    };
    if (usage != MemoryUsage::DeviceLocal ||
        !FitsDeviceBufferPool(ci.size, min_alignment, device.GetDeviceBufferPoolBlockSize()) ||
        !CreateBufferInSeparatePool(ci, alloc_ci, handle, allocation, alloc_info)) {
        VkResult result = create(alloc_ci);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
            // Over the device memory budget, as images are in CreateImage: buffers have no
            // unbacked fallback, and the vk::Exception a failed staging or buffer cache
            // allocation throws from the GPU thread aborts the process. Phones share RAM with
            // the GPU, so the budget is often lower than the memory that is really free.
            static std::atomic<u32> logged{};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 32) {
                LOG_WARNING(Render_Vulkan,
                            "Buffer of {} bytes (usage {}) is over the memory budget; "
                            "allocating it anyway",
                            ci.size, static_cast<u32>(usage));
            }
            // The texture cache answers each pressure event by keeping more device memory free.
            // Upload and download buffers live in host memory on a discrete GPU, so they only
            // count when the heaps are shared or the buffer asked for device-local memory.
            if (device.IsIntegrated() || usage == MemoryUsage::DeviceLocal ||
                usage == MemoryUsage::Stream) {
                pressure_events.fetch_add(1, std::memory_order_relaxed);
            }
            VmaAllocationCreateInfo relaxed = alloc_ci;
            relaxed.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
            result = create(relaxed);
#if defined(__PROSPERO__) // PS5
            result = RetryAfterRecovery(result, ci.size, Eden::Recovery::Site::Buffer,
                                        [&] { return create(relaxed); });
#endif // PS5
        }
        if (result != VK_SUCCESS) {
            return result;
        }
    }
    vmaGetAllocationMemoryProperties(allocator, allocation, &property_flags);
    TagAllocation(allocator, allocation, BufferOwnerTag(usage));
    if (usage == MemoryUsage::DeviceLocal) {
        NoteHostPlacement(allocation, alloc_info.size, false);
    }

    // Log GPU memory allocation for buffers
    if (GPU::Logging::IsActive() &&
        Settings::values.gpu_log_memory_tracking.GetValue()) {
        GPU::Logging::GPULogger::GetInstance().LogMemoryAllocation(
            reinterpret_cast<uintptr_t>(alloc_info.deviceMemory),
            static_cast<u64>(alloc_info.size),
            property_flags
        );
    }

    u8 *data = reinterpret_cast<u8 *>(alloc_info.pMappedData);
    const std::span<u8> mapped_data = data ? std::span<u8>{data, ci.size} : std::span<u8>{};
    const bool is_coherent = (property_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;

    const vk::MemoryLocation location{
        .memory = alloc_info.deviceMemory,
        .offset = alloc_info.offset,
        .memory_type = alloc_info.memoryType,
    };
    buffer = vk::Buffer(handle, *device.GetLogical(), allocator, allocation, mapped_data,
                        is_coherent, location, device.GetDispatchLoader());
    return VK_SUCCESS;
}

vk::Buffer MemoryAllocator::CreateBuffer(const VkBufferCreateInfo &ci, MemoryUsage usage,
                                         VkDeviceSize min_alignment) const {
    vk::Buffer buffer;
    vk::Check(AllocateBuffer(ci, usage, min_alignment, buffer));
    return buffer;
}

MemoryCommit MemoryAllocator::Commit(const VkMemoryRequirements &reqs, MemoryUsage usage)
{
    const auto vma_usage = MemoryUsageVma(usage);
    VmaAllocationCreateInfo ci{};
    ci.flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | MemoryUsageVmaFlags(usage);
    ci.usage = vma_usage;
    ci.memoryTypeBits = reqs.memoryTypeBits & valid_memory_types;
    ci.requiredFlags = 0;
    ci.preferredFlags = MemoryUsagePreferredVmaFlags(usage);

    VmaAllocation a{};
    VmaAllocationInfo info{};

    VkResult res = vmaAllocateMemory(allocator, &reqs, &ci, &a, &info);

    if (res != VK_SUCCESS) {
        // Relax 1: drop budget constraint
        auto ci2 = ci;
        ci2.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        res = vmaAllocateMemory(allocator, &reqs, &ci2, &a, &info);

        // Relax 2: if we preferred DEVICE_LOCAL, drop that preference
        if (res != VK_SUCCESS && (ci.preferredFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            auto ci3 = ci2;
            ci3.preferredFlags &= ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            res = vmaAllocateMemory(allocator, &reqs, &ci3, &a, &info);
        }
#if defined(__PROSPERO__) // PS5
        // (Ours, 5863e62: upstream only retries images and buffers.)
        res = RetryAfterRecovery(res, reqs.size, Eden::Recovery::Site::Buffer,
                                 [&] { return vmaAllocateMemory(allocator, &reqs, &ci2, &a, &info); });
#endif // PS5
    }

    vk::Check(res);
    TagAllocation(allocator, a, "commit-memory");
    return MemoryCommit(allocator, a, info);
}

MemoryCommit MemoryAllocator::Commit(const vk::Buffer &buffer, MemoryUsage usage) {
    // Allocate memory appropriate for this buffer automatically
    const auto vma_usage = MemoryUsageVma(usage);

    VmaAllocationCreateInfo ci{};
    ci.flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | MemoryUsageVmaFlags(usage);
    ci.usage = vma_usage;
    ci.requiredFlags = 0;
    ci.preferredFlags = MemoryUsagePreferredVmaFlags(usage);
    ci.pool = VK_NULL_HANDLE;
    ci.pUserData = nullptr;
    ci.priority = 0.0f;

    const VkBuffer raw = *buffer;

    VmaAllocation a{};
    VmaAllocationInfo info{};

    // Let VMA infer memory requirements from the buffer
    VkResult res = vmaAllocateMemoryForBuffer(allocator, raw, &ci, &a, &info);

    if (res != VK_SUCCESS) {
        auto ci2 = ci;
        ci2.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        res = vmaAllocateMemoryForBuffer(allocator, raw, &ci2, &a, &info);

        if (res != VK_SUCCESS && (ci.preferredFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            auto ci3 = ci2;
            ci3.preferredFlags &= ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            res = vmaAllocateMemoryForBuffer(allocator, raw, &ci3, &a, &info);
        }
#if defined(__PROSPERO__) // PS5
        // (Ours, 5863e62: upstream only retries images and buffers.)
        const VkMemoryRequirements requirements = device.GetLogical().GetBufferMemoryRequirements(raw);
        res = RetryAfterRecovery(res, requirements.size, Eden::Recovery::Site::Buffer, [&] {
            return vmaAllocateMemoryForBuffer(allocator, raw, &ci2, &a, &info);
        });
#endif // PS5
    }

    vk::Check(res);
    TagAllocation(allocator, a, "commit-buffer");
    vk::Check(vmaBindBufferMemory2(allocator, a, 0, raw, nullptr));
    return MemoryCommit(allocator, a, info);
}

#ifdef _WIN32
namespace {
/// The DXGI adapter of the Vulkan device (matched by LUID), or null. Looked up again when the
/// device changes (another GPU picked between sessions).
IDXGIAdapter3* FindDxgiAdapter(const Device& device) {
    VkPhysicalDeviceIDProperties id{};
    id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &id;
    device.GetPhysical().GetProperties2(properties);
    if (!id.deviceLUIDValid) {
        return nullptr;
    }
    LUID luid{};
    std::memcpy(&luid, id.deviceLUID, sizeof(luid));
    static LUID cached_luid{};
    static IDXGIAdapter3* cached{};
    if (cached != nullptr && cached_luid.LowPart == luid.LowPart &&
        cached_luid.HighPart == luid.HighPart) {
        return cached;
    }
    if (cached != nullptr) {
        cached->Release();
        cached = nullptr;
    }
    cached_luid = luid;
    const HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    if (dxgi == nullptr) {
        return nullptr;
    }
    using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
    const auto create =
        reinterpret_cast<CreateFactory>(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1")));
    IDXGIFactory4* factory{};
    if (create == nullptr ||
        FAILED(create(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory)))) {
        return nullptr;
    }
    if (FAILED(factory->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter3),
                                          reinterpret_cast<void**>(&cached)))) {
        cached = nullptr;
    }
    factory->Release();
    return cached;
}
} // Anonymous namespace
#endif

void LogMemoryTrace(const Device& device) {
    const Common::ProcessMemoryUsage process = Common::GetProcessMemoryUsage();
    LOG_INFO(Render_Vulkan,
             "Memory trace: process commit {} MiB, working set {} MiB (private {} MiB), system "
             "commit {} of {} MiB",
             process.commit >> 20, process.working_set >> 20, process.private_working_set >> 20,
             process.system_commit >> 20, process.system_commit_limit >> 20);
#ifdef _WIN32
    // This process's use of the card's memory (local) and of system memory for the GPU
    // (non-local: host memory types, and what the OS moved out of video memory).
    IDXGIAdapter3* const adapter = FindDxgiAdapter(device);
    DXGI_QUERY_VIDEO_MEMORY_INFO local{};
    DXGI_QUERY_VIDEO_MEMORY_INFO non_local{};
    if (adapter != nullptr &&
        SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) &&
        SUCCEEDED(
            adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local))) {
        LOG_INFO(Render_Vulkan,
                 "Memory trace: DXGI local {} of {} MiB, non-local {} of {} MiB",
                 local.CurrentUsage >> 20, local.Budget >> 20, non_local.CurrentUsage >> 20,
                 non_local.Budget >> 20);
    }
#endif
    const VmaAllocator allocator = device.GetAllocator();
    const VkPhysicalDeviceMemoryProperties* properties{};
    vmaGetMemoryProperties(allocator, &properties);
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator, budgets.data());
    std::string heaps;
    for (u32 heap = 0; heap < properties->memoryHeapCount; ++heap) {
        const VmaBudget& budget = budgets[heap];
        fmt::format_to(std::back_inserter(heaps), "{}{} ({}): driver {} of {} MiB, VMA {}/{} MiB",
                       heap == 0 ? "" : "; ", heap,
                       (properties->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0
                           ? "local"
                           : "host",
                       budget.usage >> 20, budget.budget >> 20,
                       budget.statistics.allocationBytes >> 20,
                       budget.statistics.blockBytes >> 20);
    }
    LOG_INFO(Render_Vulkan, "Memory trace: heaps {}", heaps);
    VmaTotalStatistics stats{};
    vmaCalculateStatistics(allocator, &stats);
    std::string types;
    for (u32 type = 0; type < properties->memoryTypeCount; ++type) {
        const VmaStatistics& s = stats.memoryType[type].statistics;
        if (s.blockCount == 0) {
            continue;
        }
        fmt::format_to(std::back_inserter(types), "{}{} (heap {}, flags {:#x}): {} allocs {}/{} MiB",
                       types.empty() ? "" : "; ", type, properties->memoryTypes[type].heapIndex,
                       static_cast<u32>(properties->memoryTypes[type].propertyFlags),
                       s.allocationCount, s.allocationBytes >> 20, s.blockBytes >> 20);
    }
    LOG_INFO(Render_Vulkan, "Memory trace: types {}", types);
    if (VmaOwnerTags()) {
        LogOwnerTrace(allocator);
    }
}

void LogMemoryStatistics(const Device& device) {
    const VmaAllocator allocator = device.GetAllocator();
    const VkPhysicalDeviceMemoryProperties* properties{};
    vmaGetMemoryProperties(allocator, &properties);
    VmaTotalStatistics stats{};
    vmaCalculateStatistics(allocator, &stats);
    for (u32 type = 0; type < properties->memoryTypeCount; ++type) {
        const VmaStatistics& s = stats.memoryType[type].statistics;
        if (s.blockCount == 0) {
            continue;
        }
        LOG_INFO(Render_Vulkan, "VMA type {} (heap {}, flags {:#x}): {} blocks {} MiB, {} allocations {} MiB",
                 type, properties->memoryTypes[type].heapIndex,
                 static_cast<u32>(properties->memoryTypes[type].propertyFlags), s.blockCount,
                 s.blockBytes >> 20, s.allocationCount, s.allocationBytes >> 20);
    }
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator, budgets.data());
    for (u32 heap = 0; heap < properties->memoryHeapCount; ++heap) {
        LOG_INFO(Render_Vulkan, "VMA heap {}: usage {} MiB of budget {} MiB, VMA blocks {} MiB",
                 heap, budgets[heap].usage >> 20, budgets[heap].budget >> 20,
                 budgets[heap].statistics.blockBytes >> 20);
    }
}

} // namespace Vulkan
