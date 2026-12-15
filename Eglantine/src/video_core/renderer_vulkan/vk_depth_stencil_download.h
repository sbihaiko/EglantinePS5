// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vulkan/vulkan_core.h>

#include "common/alignment.h"
#include "common/common_types.h"

namespace Vulkan {

struct D24S8DownloadPlanes {
    std::array<VkBufferImageCopy, 2> copies;
    VkDeviceSize texels;

    [[nodiscard]] constexpr VkDeviceSize End() const {
        return copies[1].bufferOffset + Common::AlignUp(texels, VkDeviceSize{4});
    }
};

[[nodiscard]] constexpr D24S8DownloadPlanes SplitD24S8Download(VkBufferImageCopy copy,
                                                             VkDeviceSize begin,
                                                             VkDeviceSize alignment) {
    const auto [width, height, depth] = copy.imageExtent;
    const VkDeviceSize texels =
        VkDeviceSize{width} * height * depth * copy.imageSubresource.layerCount;
    copy.bufferOffset = Common::AlignUp(begin, alignment);
    copy.bufferRowLength = 0;
    copy.bufferImageHeight = 0;
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    auto stencil = copy;
    stencil.bufferOffset = Common::AlignUp(copy.bufferOffset + texels * 4, alignment);
    stencil.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    return {{copy, stencil}, texels};
}

template <typename Copies>
void AppendD24S8DownloadScatter(const VkBufferImageCopy& dst, VkDeviceSize src_offset,
                                VkDeviceSize dst_offset, Copies& copies) {
    const auto [width, height, depth] = dst.imageExtent;
    const VkDeviceSize row = dst.bufferRowLength ? dst.bufferRowLength : width;
    const VkDeviceSize rows = dst.bufferImageHeight ? dst.bufferImageHeight : height;
    const VkDeviceSize slices = VkDeviceSize{depth} * dst.imageSubresource.layerCount;
    dst_offset += dst.bufferOffset;
    if (row == width && (rows == height || slices == 1)) {
        copies.push_back({src_offset, dst_offset, VkDeviceSize{width} * height * slices * 4});
        return;
    }
    for (VkDeviceSize slice = 0; slice < slices; ++slice) {
        for (VkDeviceSize y = 0; y < height; ++y) {
            const VkDeviceSize dst_row = (slice * rows + y) * row * 4;
            copies.push_back({src_offset, dst_offset + dst_row, VkDeviceSize{width} * 4});
            src_offset += VkDeviceSize{width} * 4;
        }
    }
}

[[nodiscard]] constexpr bool IsD24S8DmaLayout(VkDeviceSize width_bytes, VkDeviceSize pitch_bytes,
                                             VkDeviceSize origin_bytes) {
    return width_bytes > 0 && width_bytes <= pitch_bytes &&
           (width_bytes | pitch_bytes | origin_bytes) % 4 == 0;
}

namespace DepthStencilGpuPack {

[[nodiscard]] inline bool ParseSwitch(const char* value) {
    return value != nullptr && value[0] == '1';
}

inline std::atomic<bool> g_enabled{ParseSwitch(std::getenv("EDEN_PS5_D24S8_GPU_PACK"))};

/// Called by VideoCore::CreateGPU: static initialization runs before the frontend loads its
/// settings, so a switch set only there takes effect from that point on.
inline void ReadSwitch() {
    g_enabled.store(ParseSwitch(std::getenv("EDEN_PS5_D24S8_GPU_PACK")),
                    std::memory_order_relaxed);
}

/// #143: when set to 1, single-sample D24S8 readbacks pack with the compute pass on the GPU.
[[nodiscard]] inline bool Enabled() {
    return g_enabled.load(std::memory_order_relaxed);
}

} // namespace DepthStencilGpuPack

/// The same arithmetic as EncodeD24 in vulkan_depth_stencil_pack.comp.
[[nodiscard]] inline u32 EncodeD24Depth(float depth) {
    if (!(depth > 0.0f)) {
        return 0;
    }
    if (depth >= 1.0f) {
        return 0xffffffu;
    }
    const float scaled = depth * 16777216.0f;
    const u32 whole = static_cast<u32>(scaled);
    if (depth > 0.5f) {
        return whole - 1u;
    }
    const float fraction = scaled - static_cast<float>(whole);
    return whole + static_cast<u32>(fraction >= 0.5f && fraction - 0.5f >= depth);
}

/// Packs `texels` depth words in place from the split depth and stencil planes of one buffer.
inline void PackD24S8PlaneOnCpu(std::span<u8> bytes, VkDeviceSize depth_offset,
                                VkDeviceSize stencil_offset, VkDeviceSize texels,
                                bool float_depth, bool stencil_low) {
    for (VkDeviceSize i = 0; i < texels; ++i) {
        u32 word;
        std::memcpy(&word, bytes.data() + depth_offset + i * sizeof(u32), sizeof(word));
        const u32 depth = float_depth ? EncodeD24Depth(std::bit_cast<float>(word))
                                      : (word & 0xffffffu);
        const u32 stencil = bytes[stencil_offset + i];
        word = stencil_low ? ((depth << 8) | stencil) : (depth | (stencil << 24));
        std::memcpy(bytes.data() + depth_offset + i * sizeof(u32), &word, sizeof(word));
    }
}

} // namespace Vulkan
