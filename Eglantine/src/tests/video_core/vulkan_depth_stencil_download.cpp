// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/alignment.h"
#include "common/common_types.h"
#include "common/scope_exit.h"

#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "tests/video_core/vulkan_test_device.h"
#include "video_core/renderer_vulkan/blit_image.h"
#include "video_core/renderer_vulkan/maxwell_to_vk.h"
#include "video_core/renderer_vulkan/vk_compute_pass.h"
#include "video_core/renderer_vulkan/vk_depth_stencil_download.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/surface.h"
#include "video_core/texture_cache/util.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

TEST_CASE("D24S8 downloads place odd-sized mip and layer planes at disjoint aligned offsets",
          "[video_core][d24s8_download][lavapipe]") {
    const VkBufferImageCopy copy{
        .bufferOffset = 24,
        .bufferRowLength = 5,
        .bufferImageHeight = 3,
        .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 2, 1, 2},
        .imageOffset = {7, 9, 0},
        .imageExtent = {3, 1, 1},
    };
    const auto first = Vulkan::SplitD24S8Download(copy, 9, 16);
    const auto [depth, stencil] = first.copies;
    CHECK(first.texels == 6);
    CHECK(depth.bufferOffset == 16);
    CHECK(stencil.bufferOffset == 48);
    CHECK(first.End() == 56);
    CHECK(depth.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(stencil.imageSubresource.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT);
    for (const auto& plane : first.copies) {
        CHECK(plane.bufferRowLength == 0);
        CHECK(plane.bufferImageHeight == 0);
        CHECK(plane.imageSubresource.mipLevel == 2);
        CHECK(plane.imageSubresource.baseArrayLayer == 1);
        CHECK(plane.imageSubresource.layerCount == 2);
        CHECK(plane.imageOffset.x == 7);
        CHECK(plane.imageExtent.width == 3);
    }
    const auto next = Vulkan::SplitD24S8Download(copy, first.End(), 16);
    CHECK(next.copies[0].bufferOffset == 64);
}

TEST_CASE("D24S8 scatter skips the row and slice padding",
          "[video_core][d24s8_download][lavapipe]") {
    VkBufferImageCopy dst{
        .bufferOffset = 24,
        .bufferRowLength = 5,
        .bufferImageHeight = 3,
        .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 2},
        .imageOffset = {},
        .imageExtent = {3, 2, 1},
    };
    std::vector<VkBufferCopy> copies;
    Vulkan::AppendD24S8DownloadScatter(dst, 64, 8, copies);
    REQUIRE(copies.size() == 4);
    CHECK(copies[0].dstOffset == 32);
    CHECK(copies[1].dstOffset == 52);
    CHECK(copies[2].dstOffset == 92);
    CHECK(copies[3].dstOffset == 112);
    for (std::size_t i = 0; i < copies.size(); ++i) {
        CHECK(copies[i].srcOffset == 64 + i * 12);
        CHECK(copies[i].size == 12);
    }
    copies.clear();
    dst.bufferRowLength = 0;
    dst.bufferImageHeight = 0;
    Vulkan::AppendD24S8DownloadScatter(dst, 64, 8, copies);
    REQUIRE(copies.size() == 1);
    CHECK(copies[0].srcOffset == 64);
    CHECK(copies[0].dstOffset == 32);
    CHECK(copies[0].size == 48);
}

TEST_CASE("D24S8 DMA rejects pitches or origins that cut through a texel",
          "[video_core][d24s8_download][lavapipe]") {
    CHECK(Vulkan::IsD24S8DmaLayout(12, 16, 4));
    CHECK_FALSE(Vulkan::IsD24S8DmaLayout(12, 13, 4));
    CHECK_FALSE(Vulkan::IsD24S8DmaLayout(10, 16, 4));
    CHECK_FALSE(Vulkan::IsD24S8DmaLayout(12, 16, 2));
    CHECK_FALSE(Vulkan::IsD24S8DmaLayout(12, 8, 4));
    CHECK_FALSE(Vulkan::IsD24S8DmaLayout(0, 16, 4));
}

TEST_CASE("D24S8 CPU packing matches the shader arithmetic and both byte orders",
          "[video_core][d24s8_download][lavapipe]") {
    CHECK(Vulkan::EncodeD24Depth(-1.0f) == 0u);
    CHECK(Vulkan::EncodeD24Depth(0.0f) == 0u);
    CHECK(Vulkan::EncodeD24Depth(std::numeric_limits<float>::quiet_NaN()) == 0u);
    CHECK(Vulkan::EncodeD24Depth(0.25f) == 0x400000u);
    CHECK(Vulkan::EncodeD24Depth(0.5f) == 0x800000u);
    CHECK(Vulkan::EncodeD24Depth(1.0f) == 0xffffffu);
    CHECK(Vulkan::EncodeD24Depth(2.0f) == 0xffffffu);

    std::vector<u8> bytes(64, 0xAA);
    constexpr VkDeviceSize depth_offset = 8;
    constexpr VkDeviceSize stencil_offset = 40;
    constexpr VkDeviceSize texels = 5;
    const std::array<u32, texels> depth_words{
        0xAB123456u, 0x00100001u, 0x00000000u, 0x00ffffffu, 0xCD000203u,
    };
    const std::array<u8, texels> stencil_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::memcpy(bytes.data() + depth_offset, depth_words.data(), sizeof(depth_words));
    std::memcpy(bytes.data() + stencil_offset, stencil_bytes.data(), sizeof(stencil_bytes));
    std::vector<u8> expected = bytes;
    for (size_t i = 0; i < texels; ++i) {
        const u32 depth = depth_words[i] & 0xffffffu;
        const u32 packed = depth | (static_cast<u32>(stencil_bytes[i]) << 24);
        std::memcpy(expected.data() + depth_offset + i * 4, &packed, sizeof(packed));
    }
    Vulkan::PackD24S8PlaneOnCpu(bytes, depth_offset, stencil_offset, texels, false, false);
    CHECK(bytes == expected);

    std::fill(bytes.begin(), bytes.end(), 0xAA);
    const std::array<u32, texels> float_words{
        std::bit_cast<u32>(0.25f),
        std::bit_cast<u32>(0.5f),
        std::bit_cast<u32>(1.0f),
        std::bit_cast<u32>(-1.0f),
        std::bit_cast<u32>(0.0f),
    };
    const std::array<u32, texels> encoded{
        0x400000u,
        0x800000u,
        0xffffffu,
        0x000000u,
        0x000000u,
    };
    std::memcpy(bytes.data() + depth_offset, float_words.data(), sizeof(float_words));
    std::memcpy(bytes.data() + stencil_offset, stencil_bytes.data(), sizeof(stencil_bytes));
    expected = bytes;
    for (size_t i = 0; i < texels; ++i) {
        const u32 packed = (encoded[i] << 8) | stencil_bytes[i];
        std::memcpy(expected.data() + depth_offset + i * 4, &packed, sizeof(packed));
    }
    Vulkan::PackD24S8PlaneOnCpu(bytes, depth_offset, stencil_offset, texels, true, true);
    CHECK(bytes == expected);
}

namespace {

using VideoCore::Surface::PixelFormat;

struct D24S8Harness {
    D24S8Harness()
        : allocator(*test.device), scheduler(*test.device, tracker),
          staging(*test.device, allocator, scheduler, nullptr, 8),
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

// The same reading as DepthStencilGpuPack::ReadSwitch: the pack is on only when the variable is 1.
bool GpuPackSwitchInEnvironment() {
    const char* const value = std::getenv("EDEN_PS5_D24S8_GPU_PACK");
    return value != nullptr && value[0] == '1';
}

VideoCommon::ImageInfo DownloadInfo(PixelFormat format) {
    VideoCommon::ImageInfo info;
    info.format = format;
    info.type = VideoCommon::ImageType::e2D;
    info.size = {7, 4, 1};
    info.resources.levels = 1;
    info.resources.layers = 1;
    info.layer_stride = VideoCommon::CalculateLayerStride(info);
    info.maybe_unaligned_layer_stride = VideoCommon::CalculateLayerSize(info);
    return info;
}

u32 ExpectedPackedWord(u32 raw_depth, u8 stencil, bool float_depth, bool stencil_low) {
    const u32 depth = float_depth ? Vulkan::EncodeD24Depth(std::bit_cast<float>(raw_depth))
                                  : (raw_depth & 0xffffffu);
    return stencil_low ? ((depth << 8) | stencil)
                       : (depth | (static_cast<u32>(stencil) << 24));
}

// Downloads one image with three regions: a dense odd-height region, a row-padded region, and a
// dense odd-width region. The expected bytes are built from the seed texels and the guest layout,
// not from the image downloader.
void CheckImageDownload(D24S8Harness& h, PixelFormat format, GPUVAddr gpu_addr, bool packed) {
    constexpr u32 width = 7;
    constexpr u32 height = 4;
    constexpr VkDeviceSize depth_offset = 64;
    constexpr VkDeviceSize stencil_offset = 256;
    constexpr VkDeviceSize upload_size = 320;
    constexpr size_t dest_depth_base = 64;
    constexpr size_t dest_total = 640;

    Vulkan::Image image(h.runtime, DownloadInfo(format), gpu_addr, 0);
    REQUIRE_FALSE(image.OutOfMemory());
    REQUIRE(image.CanPackDepthStencil());
    SCOPE_EXIT {
        h.scheduler.Finish();
    };

    const VkFormat host_format =
        Vulkan::MaxwellToVK::SurfaceFormat(*h.test.device, Vulkan::FormatType::Optimal, false,
                                           format)
            .format;
    REQUIRE((host_format == VK_FORMAT_D24_UNORM_S8_UINT ||
             host_format == VK_FORMAT_D32_SFLOAT_S8_UINT));
    const bool float_depth = host_format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    const bool stencil_low = format == PixelFormat::S8_UINT_D24_UNORM;

    std::vector<u32> depth_words(width * height);
    std::vector<u8> stencil_bytes(width * height);
    constexpr std::array<float, 5> float_values{0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    for (u32 i = 0; i < width * height; ++i) {
        stencil_bytes[i] = static_cast<u8>((i * 29u + 0x31u) & 0xffu);
        depth_words[i] = float_depth ? std::bit_cast<u32>(float_values[i % float_values.size()])
                                     : ((0x00123456u + i * 0x00020301u) & 0xffffffu);
    }

    const auto upload = h.staging.Request(upload_size, Vulkan::MemoryUsage::Upload);
    REQUIRE(upload.buffer != VK_NULL_HANDLE);
    std::fill(upload.mapped_span.begin(), upload.mapped_span.end(), u8{0xEE});
    std::memcpy(upload.mapped_span.data() + depth_offset, depth_words.data(),
                depth_words.size() * sizeof(u32));
    std::memcpy(upload.mapped_span.data() + stencil_offset, stencil_bytes.data(),
                stencil_bytes.size());

    const VkImage image_handle = image.Handle();
    const VkBuffer upload_buffer = upload.buffer;
    const VkDeviceSize upload_offset = upload.offset;
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([image_handle, upload_buffer, upload_offset](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkMemoryBarrier host_to_transfer{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                               host_to_transfer);
        const VkImageMemoryBarrier init_barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image_handle,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, init_barrier);
        const VkBufferImageCopy depth_copy{
            .bufferOffset = upload_offset + depth_offset,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, 1},
        };
        const VkBufferImageCopy stencil_copy{
            .bufferOffset = upload_offset + stencil_offset,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, 1},
        };
        cmdbuf.CopyBufferToImage(upload_buffer, image_handle,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, depth_copy);
        cmdbuf.CopyBufferToImage(upload_buffer, image_handle,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, stencil_copy);
        const VkImageMemoryBarrier ready_barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image_handle,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0, ready_barrier);
    });

    const std::array<VideoCommon::BufferImageCopy, 3> copies{{
        {
            .buffer_offset = 8,
            .buffer_size = 0,
            .buffer_row_length = 0,
            .buffer_image_height = 0,
            .image_subresource = {0, 0, 1},
            .image_offset = {0, 0, 0},
            .image_extent = {5, 2, 1},
        },
        {
            .buffer_offset = 256,
            .buffer_size = 0,
            .buffer_row_length = 7,
            .buffer_image_height = 0,
            .image_subresource = {0, 0, 1},
            .image_offset = {1, 2, 0},
            .image_extent = {4, 2, 1},
        },
        {
            .buffer_offset = 400,
            .buffer_size = 0,
            .buffer_row_length = 0,
            .buffer_image_height = 0,
            .image_subresource = {0, 0, 1},
            .image_offset = {0, 3, 0},
            .image_extent = {3, 1, 1},
        },
    }};

    std::vector<u8> expected(dest_total, 0xCD);
    for (const auto& copy : copies) {
        const size_t pitch_texels =
            copy.buffer_row_length != 0 ? copy.buffer_row_length : copy.image_extent.width;
        for (u32 y = 0; y < copy.image_extent.height; ++y) {
            for (u32 x = 0; x < copy.image_extent.width; ++x) {
                const u32 ix = static_cast<u32>(copy.image_offset.x) + x;
                const u32 iy = static_cast<u32>(copy.image_offset.y) + y;
                const size_t texel = static_cast<size_t>(iy) * width + ix;
                const u32 word = ExpectedPackedWord(depth_words[texel], stencil_bytes[texel],
                                                    float_depth, stencil_low);
                const size_t offset = dest_depth_base + copy.buffer_offset +
                                      (static_cast<size_t>(y) * pitch_texels + x) * 4;
                REQUIRE(offset + 4 <= expected.size());
                std::memcpy(expected.data() + offset, &word, sizeof(word));
            }
        }
    }

    const auto dest = h.staging.Request(dest_total, Vulkan::MemoryUsage::Download);
    REQUIRE(dest.buffer != VK_NULL_HANDLE);
    REQUIRE(dest.offset == 0);
    REQUIRE(dest.mapped_span.size() >= dest_total);
    std::fill(dest.mapped_span.begin(), dest.mapped_span.begin() + dest_total, u8{0xCD});

    image.DownloadMemory(dest.buffer, dest_depth_base, copies);
    h.scheduler.Finish();
    // The main copy writes depth and stencil over the same bytes, so only the packed path has
    // defined bytes to compare.
    if (packed) {
        CHECK(std::equal(expected.begin(), expected.end(), dest.mapped_span.begin()));
    }
}

// The compute pass on its own, with both depth word formats, both stencil byte orders, unaligned
// texel count (13), and a non-zero plane offset.
void CheckComputePack(D24S8Harness& h, bool float_depth, bool stencil_low) {
    constexpr VkDeviceSize texels = 13;
    const auto alignment =
        (std::max)(h.test.device->GetStorageBufferAlignment(), VkDeviceSize{4});
    const VkDeviceSize depth_offset = alignment;
    const VkDeviceSize stencil_offset =
        Common::AlignUp(depth_offset + texels * 4, alignment);
    const VkDeviceSize total = stencil_offset + Common::AlignUp(texels, VkDeviceSize{4});

    const auto map = h.staging.Request(total, Vulkan::MemoryUsage::Download);
    REQUIRE(map.buffer != VK_NULL_HANDLE);
    REQUIRE(map.offset == 0);
    REQUIRE(map.mapped_span.size() >= total);
    std::fill(map.mapped_span.begin(), map.mapped_span.begin() + total, u8{0xA5});

    constexpr std::array<float, texels> float_values{
        0.0f,        -0.5f,         0.25f,        0.5f,          0.75f,
        1.0f,        1.5f,          0.125f,       0.33333334f,   0.999999f,
        0.5000001f,  0.9f,          std::numeric_limits<float>::quiet_NaN(),
    };
    for (size_t i = 0; i < texels; ++i) {
        const u32 raw = float_depth
                            ? std::bit_cast<u32>(float_values[i])
                            : (0xAB000000u | ((0x00112233u + static_cast<u32>(i) * 0x00040507u) &
                                              0xffffffu));
        std::memcpy(map.mapped_span.data() + depth_offset + i * 4, &raw, sizeof(raw));
        map.mapped_span[stencil_offset + i] = static_cast<u8>((0x10u + i * 31u) & 0xffu);
    }

    std::vector<u8> expected(map.mapped_span.begin(), map.mapped_span.begin() + total);
    Vulkan::PackD24S8PlaneOnCpu(expected, depth_offset, stencil_offset, texels, float_depth,
                                stencil_low);

    const VkBuffer buffer = map.buffer;
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkMemoryBarrier host_to_compute{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                               host_to_compute);
    });

    Vulkan::DepthStencilPackPass pass(*h.test.device, h.scheduler, h.descriptors, h.queue);
    pass.Pack(buffer, depth_offset, stencil_offset, texels, float_depth, stencil_low);

    h.scheduler.Record([](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkMemoryBarrier compute_to_host{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                               compute_to_host);
    });
    h.scheduler.Finish();
    CHECK(std::equal(expected.begin(), expected.end(), map.mapped_span.begin()));
}

void CheckDepthStencilPack(bool gpu_pack) {
    D24S8Harness h;
    REQUIRE(Vulkan::DepthStencilGpuPack::Enabled() == gpu_pack);
    REQUIRE_FALSE(h.runtime.depth_stencil_pack_pass.has_value());

    CheckImageDownload(h, PixelFormat::D24_UNORM_S8_UINT, 0x100000, gpu_pack);
    if (gpu_pack) {
        REQUIRE(h.runtime.depth_stencil_pack_pass.has_value());
    } else {
        REQUIRE_FALSE(h.runtime.depth_stencil_pack_pass.has_value());
    }
    CheckImageDownload(h, PixelFormat::S8_UINT_D24_UNORM, 0x200000, gpu_pack);
    if (gpu_pack) {
        REQUIRE(h.runtime.depth_stencil_pack_pass.has_value());
        for (const bool float_depth : {false, true}) {
            for (const bool stencil_low : {false, true}) {
                CheckComputePack(h, float_depth, stencil_low);
            }
        }
    } else {
        REQUIRE_FALSE(h.runtime.depth_stencil_pack_pass.has_value());
    }
}

} // anonymous namespace

// #143: D24S8 readbacks pack in a compute pass when EDEN_PS5_D24S8_GPU_PACK=1. The switch is
// read once at start, so each case runs in its own process with the environment it tests: the
// release job runs [vulkan_d24s8_pack_off] with the variable unset and [vulkan_d24s8_pack] with
// it set to 1.
TEST_CASE("D24S8 readback keeps the main copy when EDEN_PS5_D24S8_GPU_PACK is off",
          "[vulkan_d24s8_pack_off][lavapipe]") {
    if (GpuPackSwitchInEnvironment()) {
        SKIP("EDEN_PS5_D24S8_GPU_PACK=1: the GPU-pack case runs instead");
    }
    CheckDepthStencilPack(false);
}

TEST_CASE("D24S8 pack switch keeps its start value until ReadSwitch runs again",
          "[d24s8_switch_read_once]") {
    const bool start = Vulkan::DepthStencilGpuPack::Enabled();
    REQUIRE(setenv("EDEN_PS5_D24S8_GPU_PACK", start ? "0" : "1", 1) == 0);
    CHECK(Vulkan::DepthStencilGpuPack::Enabled() == start);
    Vulkan::DepthStencilGpuPack::ReadSwitch();
    CHECK(Vulkan::DepthStencilGpuPack::Enabled() == !start);
    REQUIRE(setenv("EDEN_PS5_D24S8_GPU_PACK", start ? "1" : "0", 1) == 0);
    Vulkan::DepthStencilGpuPack::ReadSwitch();
}

TEST_CASE("D24S8 GPU-packed readback bytes equal the CPU path on lavapipe",
          "[vulkan_d24s8_pack][lavapipe]") {
    if (!GpuPackSwitchInEnvironment()) {
        SKIP("EDEN_PS5_D24S8_GPU_PACK is not 1: the CPU-pack case runs instead");
    }
    CheckDepthStencilPack(true);
}
