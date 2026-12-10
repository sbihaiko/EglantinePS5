// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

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

// (EglantinePS5) EDEN_PIPELINE_FAIL_MEMO=1 (unset or another value: off), read once. The driver
// answers VK_ERROR_OUT_OF_DEVICE_MEMORY for every pipeline whose shader it does not have
// (tools/patch-radv-pipeline-shader-null.py), short of memory or not. Two cached pipelines of
// Ocarina of Time fail that way at every try ("vertex stage without a shader"): a boot logged 10
// such failures, the try and the four retries of each, and every retry first asked the guest
// memory service for 64 MiB, with 9.4 GiB of the pool free (2026-12-08). With the switch a
// failure that finds the pool with room is not taken for a want of memory: the build asks for
// nothing, runs once more, and when that fails with room too its key is remembered and never goes
// to the driver again in this process. A failure that finds the pool short is retried as without
// the switch, and is not remembered. When the key is remembered, Eden writes one LOG line for it
// (#16): the drop is Eden's own decision, and the line names the create info's stage flags,
// whether its vertex stage held a shader module, and the driver guard's line ("vertex stage
// without a shader", binaries[MESA_SHADER_VERTEX] null), so that the log keeps the reason the
// memo stops the repeats.

/// The pool's largest free block from which a failed build did not fail for want of memory: four
/// times the 64 MiB a retry asks back, free in one block already. A first guess, not measured.
inline constexpr std::uint64_t PipelineFailRoomBytes = std::uint64_t{256} << 20;

/// Tries of one build that fail with that room before the failure stands. Two: the room is read
/// after the failure, and another thread may have freed it in between.
inline constexpr unsigned PipelineFailTriesWithRoom = 2;

/// Key hashes remembered at most (8 bytes each). Past that a failure with room still ends its
/// build without a request for memory; its key is only not remembered.
inline constexpr std::size_t PipelineFailMemoKeys = 4096;

/// What a retryable failure does with EDEN_PIPELINE_FAIL_MEMO on.
enum class PipelineFailAction {
    Recover,    ///< The pool is short, or its room is unknown: memory is asked back, as without it
    BuildAgain, ///< The pool has room: the build runs again and asks for nothing
    GiveUp,     ///< The build failed with room PipelineFailTriesWithRoom times: the failure stands
};

/// @param room_known      Whether the pool's largest free block could be read.
/// @param room            That block, in bytes.
/// @param tries_with_room Earlier tries of this build that failed with room.
[[nodiscard]] constexpr PipelineFailAction PipelineFailActionFor(
    bool room_known, std::uint64_t room, unsigned tries_with_room) noexcept {
    if (!room_known || room < PipelineFailRoomBytes) {
        return PipelineFailAction::Recover;
    }
    return tries_with_room + 1 >= PipelineFailTriesWithRoom ? PipelineFailAction::GiveUp
                                                            : PipelineFailAction::BuildAgain;
}
// A short pool, or one that cannot be read, is asked for memory whatever came before.
static_assert(PipelineFailActionFor(false, 0, 0) == PipelineFailAction::Recover);
static_assert(PipelineFailActionFor(false, ~std::uint64_t{0}, 1) == PipelineFailAction::Recover);
static_assert(PipelineFailActionFor(true, PipelineFailRoomBytes - 1, 1) ==
              PipelineFailAction::Recover);
// With room: one more try that asks for nothing, then the failure stands.
static_assert(PipelineFailActionFor(true, PipelineFailRoomBytes, 0) ==
              PipelineFailAction::BuildAgain);
static_assert(PipelineFailActionFor(true, PipelineFailRoomBytes, 1) == PipelineFailAction::GiveUp);
static_assert(PipelineFailActionFor(true, std::uint64_t{9420} << 20, 1) ==
              PipelineFailAction::GiveUp);
// The tries with room are fewer than the retries: a build that gives up does so within them.
static_assert(PipelineFailTriesWithRoom <= PipelineBuildRetries);

/// On the console, for a retryable failure: asks the guest memory service for memory back, waits
/// PipelineBuildRetryWaitMs when less came than asked, and returns true: the caller builds again.
/// False: the failure stands. The driver fails a pipeline whose shader it could not make
/// (tools/patch-radv-pipeline-shader-null.py); without another try its draws are dropped for the
/// session (mesh emulation: doors and props).
/// With EDEN_PIPELINE_FAIL_MEMO it follows PipelineFailActionFor first. `key_hash` is the graphics
/// pipeline's key, remembered when the build gives up; `tries_with_room` belongs to one build,
/// starts at 0 and counts its tries that failed with room. `stage_flags` is the create info's
/// stage mask and `vertex_module` says whether its vertex stage held a shader module; the drop
/// decision line names both, so that the log says why Eden stopped building the key.
[[nodiscard]] bool RecoverForPipelineRetry(VkResult result, unsigned attempt,
                                           std::uint64_t key_hash, unsigned& tries_with_room,
                                           VkShaderStageFlags stage_flags = 0,
                                           bool vertex_module = false);

/// EDEN_PIPELINE_FAIL_MEMO: whether a build of this graphics pipeline key gave up earlier in this
/// process (RecoverForPipelineRetry). Its build fails without a call to the driver. Always false
/// with the switch off, and outside the console.
[[nodiscard]] bool PipelineBuildKnownToFail(std::uint64_t key_hash);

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
