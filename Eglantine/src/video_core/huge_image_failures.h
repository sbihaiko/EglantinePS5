// Eden PS5 port: huge images whose allocation failed, and the record that stops the texture cache
// asking again (EDEN_HUGE_IMAGE_FAIL_FAST).
//
// Ocarina of Time's castle entry asks for a 12288x12288 D16 image (32 Mi texels or more) while the
// shared pool is near empty. The allocation fails, and the allocator then asks the guest memory
// service for memory back and tries again for up to 4 s (Eden::Recovery::Retry, video_core/eden_recovery.h);
// vulkan_memory_allocator.cpp). Recovery does not create the image: the same request fails again
// on the next frame and the retries repeat. With EDEN_HUGE_IMAGE_FAIL_FAST=1 the allocator does
// not retry a huge image, and the texture cache records the failed request at the address and
// shape its overlap resolution produced: until the pool has a free block larger than the image, a
// request that resolves to that address and shape gets the cache's no-image answer at once,
// without an allocation. The record then clears, so a later request tries once more.
//
// Huge is the texel count alone, the rule of the EDEN_LARGE_IMAGE log: width * height * depth *
// layers (depth counts as 1 when it is 0) is 32 Mi or more. The rule names no format, address or
// game; the shape a record matches is the guest address plus width, height, depth, layers, levels
// and pixel format.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace Eden::HugeImageFailFast {

/// 32 Mi texels, the count the EDEN_LARGE_IMAGE log names.
inline constexpr std::uint64_t kHugeTexels = std::uint64_t{32} << 20;

/// Whether the image's texel count makes it huge. The format and type are not part of the rule.
constexpr bool IsHuge(std::uint64_t width, std::uint64_t height, std::uint64_t depth,
                      std::uint64_t layers) noexcept {
    return width * height * (std::max)(depth, std::uint64_t{1}) * layers >= kHugeTexels;
}

/// EDEN_HUGE_IMAGE_FAIL_FAST=1: read once, off unless the environment asks for it.
inline bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_HUGE_IMAGE_FAIL_FAST");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

/// What a failed request is matched by: the guest address and the image's shape.
struct Shape {
    std::uint64_t address;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t depth;
    std::uint32_t layers;
    std::uint32_t levels;
    std::uint32_t format;

    bool operator==(const Shape&) const = default;
};

/// The huge images whose allocation failed, with the host bytes each asked for. The texture cache
/// keeps one for the session; the GPU thread is its only caller, under the texture cache's lock.
class Registry {
public:
    /// Whether the request gets the no-image answer without an allocation. A true answer counts
    /// as one skipped request, for the session log.
    bool ShouldSkip(const Shape& shape) noexcept {
        if (!Contains(shape)) {
            return false;
        }
        ++skipped_requests;
        return true;
    }

    /// Records a failed request. A shape recorded before keeps its place and takes the newest
    /// failure's bytes; records beyond the cap replace the oldest, so a later image still counts.
    void RecordFailure(const Shape& shape, std::uint64_t host_bytes) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (records[i].shape == shape) {
                records[i].host_bytes = host_bytes;
                return;
            }
        }
        if (count < kMaxRecords) {
            records[count++] = Record{shape, host_bytes};
            return;
        }
        records[oldest] = Record{shape, host_bytes};
        oldest = (oldest + 1) % kMaxRecords;
    }

    /// Clears every record whose image the pool's largest free block is now larger than. The next
    /// request for a cleared shape tries the allocation once.
    void ClearCovered(std::uint64_t largest_free_block) noexcept {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (records[i].host_bytes < largest_free_block) {
                continue;
            }
            records[kept++] = records[i];
        }
        count = kept;
        if (count == 0) {
            oldest = 0;
        }
    }

    bool Empty() const noexcept {
        return count == 0;
    }

    std::uint64_t SkippedRequests() const noexcept {
        return skipped_requests;
    }

private:
    static constexpr std::size_t kMaxRecords = 16;

    struct Record {
        Shape shape;
        std::uint64_t host_bytes;
    };

    bool Contains(const Shape& shape) const noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (records[i].shape == shape) {
                return true;
            }
        }
        return false;
    }

    std::array<Record, kMaxRecords> records{};
    std::size_t count{};
    std::size_t oldest{};
    std::uint64_t skipped_requests{};
};

/// The session's records, and the calls to Eden::Recovery::Retry the allocator and the wrapper made (vulkan_memory_allocator.cpp).
inline Registry& Failures() noexcept {
    static Registry registry;
    return registry;
}
inline std::atomic<std::uint64_t> retry_calls{0};

} // namespace Eden::HugeImageFailFast
