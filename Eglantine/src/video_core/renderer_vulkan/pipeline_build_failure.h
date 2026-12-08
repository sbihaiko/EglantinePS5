// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// vulkan_core.h only: video_core/vulkan_common/vulkan.h pulls in Xlib on Linux, whose
// `#define Success 0` breaks headers included after this one (nvdata.h's NvResult::Success).
#include <vulkan/vulkan_core.h>

namespace Vulkan {

/// Called when a driver fails a pipeline build. For VK_ERROR_OUT_OF_HOST_MEMORY, logs once per
/// session what it means: on Windows the commit limit (RAM plus page file) is reached, which a
/// Switch 2 game's 14 GiB of committed guest memory makes likely on 16 GB hosts (#462).
void ReportPipelineBuildFailure(VkResult result);

/// Times a build the driver failed for want of memory runs again (RecoverForPipelineRetry).
inline constexpr unsigned PipelineBuildRetries = 4;

/// Whether a build that failed with `result`, and ran again `attempt` times already, runs again:
/// the driver ran out of memory and tries are left. Any other failure is final.
[[nodiscard]] constexpr bool PipelineBuildRetryable(VkResult result, unsigned attempt) noexcept {
    return attempt < PipelineBuildRetries &&
           (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY);
}
static_assert(PipelineBuildRetryable(VK_ERROR_OUT_OF_DEVICE_MEMORY, 0));
static_assert(PipelineBuildRetryable(VK_ERROR_OUT_OF_HOST_MEMORY, PipelineBuildRetries - 1));
static_assert(!PipelineBuildRetryable(VK_ERROR_OUT_OF_DEVICE_MEMORY, PipelineBuildRetries));
static_assert(!PipelineBuildRetryable(VK_ERROR_INITIALIZATION_FAILED, 0));
static_assert(!PipelineBuildRetryable(VK_ERROR_DEVICE_LOST, 0));

/// Milliseconds RecoverForPipelineRetry waits before the build runs again `attempt` + 1 times,
/// when the guest memory service gave back less than it was asked for. The service finds more
/// cold memory every second or two, so the waits grow and together are longer than that.
[[nodiscard]] constexpr unsigned PipelineBuildRetryWaitMs(unsigned attempt) noexcept {
    constexpr unsigned waits[PipelineBuildRetries]{100, 250, 500, 1250};
    return attempt < PipelineBuildRetries ? waits[attempt] : 0;
}
/// The longest time the retries of one build wait, in milliseconds.
[[nodiscard]] constexpr unsigned PipelineBuildRetryWindowMs() noexcept {
    unsigned total = 0;
    for (unsigned attempt = 0; attempt < PipelineBuildRetries; ++attempt) {
        total += PipelineBuildRetryWaitMs(attempt);
    }
    return total;
}
// Two seconds at least: one full round of the service. Each wait is longer than the one before.
static_assert(PipelineBuildRetryWindowMs() >= 2000);
static_assert(PipelineBuildRetryWaitMs(0) > 0);
static_assert(PipelineBuildRetryWaitMs(1) > PipelineBuildRetryWaitMs(0));
static_assert(PipelineBuildRetryWaitMs(PipelineBuildRetries - 1) >
              PipelineBuildRetryWaitMs(PipelineBuildRetries - 2));
static_assert(PipelineBuildRetryWaitMs(PipelineBuildRetries) == 0);

/// On the console, for a retryable failure: asks the guest memory service for memory back, waits
/// PipelineBuildRetryWaitMs when less came than asked, and returns true: the caller builds again.
/// False: the failure stands. The driver fails a pipeline whose shader it could not make
/// (tools/patch-radv-pipeline-shader-null.py); without another try its draws are dropped for the
/// session (mesh emulation: doors and props).
[[nodiscard]] bool RecoverForPipelineRetry(VkResult result, unsigned attempt);

/// Whether a graphics pipeline's stages hold the one that feeds the rasterizer: a vertex shader,
/// or a mesh shader. Vulkan requires it, and RADV read the vertex shader of a pipeline without
/// one through a null pointer (SIGSEGV at 0x1c2 in radv_pipeline_init_vertex_input_state).
[[nodiscard]] constexpr bool HasVertexProcessingStage(VkShaderStageFlags stages) noexcept {
    return (stages & (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_MESH_BIT_EXT)) != 0;
}
// Mesh emulation draws with a vertex shader in place of the task and mesh programs.
static_assert(HasVertexProcessingStage(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT));
static_assert(HasVertexProcessingStage(VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT));
static_assert(!HasVertexProcessingStage(VK_SHADER_STAGE_FRAGMENT_BIT));
static_assert(!HasVertexProcessingStage(VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT));
static_assert(!HasVertexProcessingStage(0));

} // namespace Vulkan
