// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "tests/video_core/vulkan_test_device.h"
#include "video_core/renderer_vulkan/blit_image.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/nx2_clear_fixes.h"
#include "video_core/texture_cache/image_view_info.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace {

using VideoCore::Surface::PixelFormat;
using Texel = std::array<u8, 4>;

constexpr u32 SIZE = 4;
constexpr VideoCommon::Region2D FULL_REGION{{0, 0}, {s32(SIZE), s32(SIZE)}};

struct ClearHarness {
    ClearHarness()
        : allocator(*test.device), scheduler(*test.device, tracker),
          staging(*test.device, allocator, scheduler, nullptr, 8),
          descriptors(*test.device, scheduler),
          blit(*test.device, scheduler, tracker, descriptors), render_passes(*test.device),
          queue(*test.device, Vulkan::UpdateDescriptorQueue::COMPUTE_FRAME_PAYLOAD_SIZE),
          runtime(*test.device, scheduler, allocator, staging, blit, render_passes, descriptors,
                  queue) {
        // VideoCore::CreateGPU reads the switch per core in the app; the harness reads it the same
        // way so EDEN_NX2_CLEAR_FIXES=0 reaches the renderer it tests.
        VideoCommon::ClearFixes::ReadSwitch();
    }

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

VideoCommon::ImageInfo TargetInfo() {
    VideoCommon::ImageInfo info;
    info.format = PixelFormat::A8B8G8R8_UNORM;
    info.type = VideoCommon::ImageType::e2D;
    info.size = {SIZE, SIZE, 1};
    info.resources = {1, 1};
    return info;
}

struct Target {
    Target(Vulkan::TextureCacheRuntime& runtime, GPUVAddr gpu_addr)
        : image(runtime, TargetInfo(), gpu_addr, 0),
          view(runtime,
               VideoCommon::ImageViewInfo(VideoCommon::ImageViewType::e2D,
                                          PixelFormat::A8B8G8R8_UNORM, {{0, 0}, {1, 1}}),
               VideoCommon::ImageId{}, image) {
        REQUIRE_FALSE(image.OutOfMemory());
    }

    Vulkan::Image image;
    Vulkan::ImageView view;
};

// Moves the targets to the general layout and zeroes them.
void ZeroTargets(Vulkan::Scheduler& scheduler, std::vector<Target*> targets) {
    std::vector<VkImage> images;
    for (const Target* target : targets) {
        images.push_back(target->image.Handle());
    }
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([images](Vulkan::vk::CommandBuffer cmdbuf) {
        for (const VkImage image : images) {
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            const VkImageMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = 0,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = range,
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0, barrier);
            cmdbuf.ClearColorImage(image, VK_IMAGE_LAYOUT_GENERAL, VkClearColorValue{}, range);
        }
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                    VK_ACCESS_MEMORY_WRITE_BIT,
                               });
    });
}

// The first texel of each colour target.
std::vector<Texel> ReadTargets(ClearHarness& h, std::vector<Target*> targets) {
    std::vector<VkImage> images;
    std::vector<Vulkan::StagingBufferRef> downloads;
    for (const Target* target : targets) {
        images.push_back(target->image.Handle());
        downloads.push_back(h.staging.Request(SIZE * SIZE * 4, Vulkan::MemoryUsage::Download));
    }
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([images, downloads](Vulkan::vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                               });
        for (size_t i = 0; i < images.size(); ++i) {
            const VkBufferImageCopy copy{
                .bufferOffset = downloads[i].offset,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = {SIZE, SIZE, 1},
            };
            cmdbuf.CopyImageToBuffer(images[i], VK_IMAGE_LAYOUT_GENERAL, downloads[i].buffer,
                                     copy);
        }
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                               });
    });
    h.scheduler.Finish();
    std::vector<Texel> texels(images.size());
    for (size_t i = 0; i < texels.size(); ++i) {
        std::copy_n(downloads[i].mapped_span.begin(), 4, texels[i].begin());
    }
    return texels;
}

VideoCommon::RenderTargets TargetsKey() {
    VideoCommon::RenderTargets key{};
    key.size = {SIZE, SIZE};
    return key;
}

} // namespace

// Slot 0 unbound and slots 1 and 2 bound: the framebuffer packs slot 2's view as its second
// attachment, but the subpass lists colour attachments by guest slot.
TEST_CASE("An in-pass colour clear names the guest slot of its target",
          "[video_core][vulkan][texture_cache][lavapipe]") {
    ClearHarness h;
    Target slot1(h.runtime, 0x100000);
    Target slot2(h.runtime, 0x200000);
    std::array<Vulkan::ImageView*, VideoCommon::NUM_RT> color_buffers{};
    color_buffers[1] = &slot1.view;
    color_buffers[2] = &slot2.view;
    Vulkan::Framebuffer framebuffer(h.runtime, color_buffers, nullptr, TargetsKey());
    REQUIRE(framebuffer.ColorAttachment(2) == 1u);

    ZeroTargets(h.scheduler, {&slot1, &slot2});
    h.scheduler.RequestRenderpass(&framebuffer);
    h.scheduler.Record([](Vulkan::vk::CommandBuffer cmdbuf) {
        VkClearValue value{};
        value.color.float32[0] = 1.0f;
        const VkClearAttachment attachment{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .colorAttachment = 2,
            .clearValue = value,
        };
        const VkClearRect rect{
            .rect = {{0, 0}, {SIZE, SIZE}},
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        cmdbuf.ClearAttachments(attachment, rect);
    });
    const auto texels = ReadTargets(h, {&slot1, &slot2});
    CHECK(texels[0] == Texel{0, 0, 0, 0});
    CHECK(texels[1] == Texel{255, 0, 0, 0});
}

TEST_CASE("A masked colour clear writes only its guest slot",
          "[video_core][vulkan][texture_cache][lavapipe]") {
    ClearHarness h;
    Target slot0(h.runtime, 0x100000);
    Target slot2(h.runtime, 0x200000);
    std::array<Vulkan::ImageView*, VideoCommon::NUM_RT> color_buffers{};
    color_buffers[0] = &slot0.view;
    color_buffers[2] = &slot2.view;
    Vulkan::Framebuffer framebuffer(h.runtime, color_buffers, nullptr, TargetsKey());

    ZeroTargets(h.scheduler, {&slot0, &slot2});
    h.blit.ClearColor(&framebuffer, 2, 0x1, {1.0f, 1.0f, 1.0f, 1.0f}, FULL_REGION);
    const auto texels = ReadTargets(h, {&slot0, &slot2});
    CHECK(texels[0] == Texel{0, 0, 0, 0});
    CHECK(texels[1] == Texel{255, 0, 0, 0});
}

// The masked clear's triangle sits at depth 0: with depth and stencil writes on it reset the
// bound depth buffer under the cleared region.
TEST_CASE("A masked colour clear leaves the bound depth buffer alone",
          "[video_core][vulkan][texture_cache][lavapipe]") {
    ClearHarness h;
    Target color(h.runtime, 0x100000);
    VideoCommon::ImageInfo depth_info = TargetInfo();
    depth_info.format = PixelFormat::D32_FLOAT;
    Vulkan::Image depth_image(h.runtime, depth_info, 0x200000, 0);
    REQUIRE_FALSE(depth_image.OutOfMemory());
    Vulkan::ImageView depth_view(h.runtime,
                                 VideoCommon::ImageViewInfo(VideoCommon::ImageViewType::e2D,
                                                            PixelFormat::D32_FLOAT,
                                                            {{0, 0}, {1, 1}}),
                                 VideoCommon::ImageId{}, depth_image);
    std::array<Vulkan::ImageView*, VideoCommon::NUM_RT> color_buffers{};
    color_buffers[0] = &color.view;
    Vulkan::Framebuffer framebuffer(h.runtime, color_buffers, &depth_view, TargetsKey());

    ZeroTargets(h.scheduler, {&color});
    const VkImage depth = depth_image.Handle();
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([depth](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkImageMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = 0,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = depth,
                                   .subresourceRange = range,
                               });
        cmdbuf.ClearDepthStencilImage(depth, VK_IMAGE_LAYOUT_GENERAL,
                                      VkClearDepthStencilValue{1.0f, 0}, range);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                    VK_ACCESS_MEMORY_WRITE_BIT,
                               });
    });
    h.blit.ClearColor(&framebuffer, 0, 0x1, {1.0f, 1.0f, 1.0f, 1.0f}, FULL_REGION);

    const auto download =
        h.staging.Request(SIZE * SIZE * 4, Vulkan::MemoryUsage::Download);
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([depth, download](Vulkan::vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                               });
        const VkBufferImageCopy copy{
            .bufferOffset = download.offset,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {SIZE, SIZE, 1},
        };
        cmdbuf.CopyImageToBuffer(depth, VK_IMAGE_LAYOUT_GENERAL, download.buffer, copy);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                               });
    });
    h.scheduler.Finish();
    float depth_value{};
    std::memcpy(&depth_value, download.mapped_span.data(), sizeof(depth_value));
    CHECK(depth_value == 1.0f);
    CHECK(ReadTargets(h, {&color})[0] == Texel{255, 0, 0, 0});
}

namespace {

VideoCommon::ImageInfo DepthInfo() {
    VideoCommon::ImageInfo info = TargetInfo();
    info.format = PixelFormat::D32_FLOAT_S8_UINT;
    return info;
}

struct DepthTarget {
    DepthTarget(Vulkan::TextureCacheRuntime& runtime, GPUVAddr gpu_addr)
        : image(runtime, DepthInfo(), gpu_addr, 0),
          view(runtime,
               VideoCommon::ImageViewInfo(VideoCommon::ImageViewType::e2D,
                                          PixelFormat::D32_FLOAT_S8_UINT, {{0, 0}, {1, 1}}),
               VideoCommon::ImageId{}, image) {
        REQUIRE_FALSE(image.OutOfMemory());
    }

    Vulkan::Image image;
    Vulkan::ImageView view;
};

void FillColor(Vulkan::Scheduler& scheduler, VkImage image, const Texel& texel) {
    VkClearColorValue value{};
    for (size_t i = 0; i < texel.size(); ++i) {
        value.float32[i] = f32(texel[i]) / 255.0f;
    }
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([image, value](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkImageMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = 0,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = range,
                               });
        cmdbuf.ClearColorImage(image, VK_IMAGE_LAYOUT_GENERAL, value, range);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                    VK_ACCESS_MEMORY_WRITE_BIT,
                               });
    });
}

void FillDepthStencil(Vulkan::Scheduler& scheduler, VkImage image, f32 depth, u32 stencil) {
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([image, depth, stencil](Vulkan::vk::CommandBuffer cmdbuf) {
        const VkImageSubresourceRange range{
            VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkImageMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = 0,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = range,
                               });
        cmdbuf.ClearDepthStencilImage(image, VK_IMAGE_LAYOUT_GENERAL,
                                      VkClearDepthStencilValue{depth, stencil}, range);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                    VK_ACCESS_MEMORY_WRITE_BIT,
                               });
    });
}

// Every texel of one aspect, in row order, with texel_bytes bytes per texel.
std::vector<u8> ReadImage(ClearHarness& h, VkImage image, VkImageAspectFlags aspect,
                          size_t texel_bytes) {
    const size_t size = SIZE * SIZE * texel_bytes;
    const auto download = h.staging.Request(size, Vulkan::MemoryUsage::Download);
    h.scheduler.RequestOutsideRenderPassOperationContext();
    h.scheduler.Record([image, aspect, download](Vulkan::vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                               });
        const VkBufferImageCopy copy{
            .bufferOffset = download.offset,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {aspect, 0, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {SIZE, SIZE, 1},
        };
        cmdbuf.CopyImageToBuffer(image, VK_IMAGE_LAYOUT_GENERAL, download.buffer, copy);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                               VkMemoryBarrier{
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .pNext = nullptr,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                               });
    });
    h.scheduler.Finish();
    const auto bytes = download.mapped_span.first(size);
    return std::vector<u8>(bytes.begin(), bytes.end());
}

std::vector<u8> Texels(const Texel& texel) {
    std::vector<u8> bytes;
    for (u32 i = 0; i < SIZE * SIZE; ++i) {
        bytes.insert(bytes.end(), texel.begin(), texel.end());
    }
    return bytes;
}

std::vector<u8> Depths(f32 depth) {
    std::vector<u8> bytes(SIZE * SIZE * sizeof(f32));
    for (size_t i = 0; i < SIZE * SIZE; ++i) {
        std::memcpy(bytes.data() + i * sizeof(f32), &depth, sizeof(f32));
    }
    return bytes;
}

} // namespace

// A full colour clear of slot 2 and masked clears of slots 0 and 2 leave every other slot, channel,
// depth and stencil texel as the sentinels set them.
TEST_CASE("A sparse-MRT clear touches only its slot, channels and aspects",
          "[video_core][vulkan][texture_cache][lavapipe]") {
    ClearHarness h;
    Target slot0(h.runtime, 0x100000);
    Target slot2(h.runtime, 0x200000);
    DepthTarget depth(h.runtime, 0x300000);
    std::array<Vulkan::ImageView*, VideoCommon::NUM_RT> color_buffers{};
    color_buffers[0] = &slot0.view;
    color_buffers[2] = &slot2.view;
    Vulkan::Framebuffer framebuffer(h.runtime, color_buffers, &depth.view, TargetsKey());

    FillColor(h.scheduler, slot0.image.Handle(), Texel{10, 20, 30, 40});
    FillColor(h.scheduler, slot2.image.Handle(), Texel{50, 60, 70, 80});
    FillDepthStencil(h.scheduler, depth.image.Handle(), 0.25f, 0x5A);

    h.scheduler.RequestRenderpass(&framebuffer);
    h.scheduler.Record([](Vulkan::vk::CommandBuffer cmdbuf) {
        VkClearValue value{};
        value.color.float32[0] = 1.0f;
        value.color.float32[2] = 1.0f;
        const VkClearAttachment attachment{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .colorAttachment = 2,
            .clearValue = value,
        };
        const VkClearRect rect{
            .rect = {{0, 0}, {SIZE, SIZE}},
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        cmdbuf.ClearAttachments(attachment, rect);
    });
    h.blit.ClearColor(&framebuffer, 0, 0x1, {1.0f, 1.0f, 1.0f, 1.0f}, FULL_REGION);
    h.blit.ClearColor(&framebuffer, 2, 0x2, {1.0f, 1.0f, 1.0f, 1.0f}, FULL_REGION);

    CHECK(ReadImage(h, slot0.image.Handle(), VK_IMAGE_ASPECT_COLOR_BIT, 4) ==
          Texels(Texel{255, 20, 30, 40}));
    CHECK(ReadImage(h, slot2.image.Handle(), VK_IMAGE_ASPECT_COLOR_BIT, 4) ==
          Texels(Texel{255, 255, 255, 0}));
    CHECK(ReadImage(h, depth.image.Handle(), VK_IMAGE_ASPECT_DEPTH_BIT, 4) == Depths(0.25f));
    CHECK(ReadImage(h, depth.image.Handle(), VK_IMAGE_ASPECT_STENCIL_BIT, 1) ==
          std::vector<u8>(SIZE * SIZE, 0x5A));
}

TEST_CASE("Rescaling state is defined again after a render pass ends",
          "[video_core][vulkan][scheduler][lavapipe]") {
    ClearHarness h;
    Target target(h.runtime, 0x100000);
    std::array<Vulkan::ImageView*, VideoCommon::NUM_RT> color_buffers{};
    color_buffers[0] = &target.view;
    Vulkan::Framebuffer framebuffer(h.runtime, color_buffers, nullptr, TargetsKey());

    h.scheduler.RequestRenderpass(&framebuffer);
    h.scheduler.Record([](Vulkan::vk::CommandBuffer) {});
    REQUIRE(h.scheduler.UpdateRescaling(true, false));
    REQUIRE_FALSE(h.scheduler.UpdateRescaling(true, false));

    h.scheduler.RequestOutsideRenderPassOperationContext();
    CHECK(h.scheduler.UpdateRescaling(true, false));
}
