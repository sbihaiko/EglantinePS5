// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// The tree has no SPIR-V execution harness for the test suites, so this test carries its own: it
// builds the program from the IR opcodes the Maxwell translator emits for ATOM.E.INC and
// ATOM.E.DEC (StorageAtomicInc32 and StorageAtomicDec32), emits it, and runs one invocation on a
// Vulkan device. It checks the word the atomic leaves in memory and the old word it returns, at
// zero, at the limit, and past the limit, where the counter wraps.

#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"

#include "tests/video_core/vulkan_test_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace {

using namespace Shader;

class StubEnvironment final : public Environment {
public:
    StubEnvironment() {
        stage = Stage::Compute;
    }
    u64 ReadInstruction(u32) override {
        return 0;
    }
    u32 ReadCbufValue(u32, u32) override {
        return 0;
    }
    TextureType ReadTextureType(u32) override {
        return TextureType::Color2D;
    }
    TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return {};
    }
    bool IsTexturePixelFormatInteger(u32) override {
        return false;
    }
    u32 ReadViewportTransformState() override {
        return 0;
    }
    u32 TextureBoundBuffer() const override {
        return 0;
    }
    u32 LocalMemorySize() const override {
        return 0;
    }
    u32 SharedMemorySize() const override {
        return 0;
    }
    std::array<u32, 3> WorkgroupSize() const override {
        return {1, 1, 1};
    }
    bool HasHLEMacroState() const override {
        return false;
    }
    std::optional<ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}
};

constexpr u32 Limit = 4;
/// The counter at word 0, and the old word the atomic returns at word 1.
constexpr std::size_t BufferWords = 8;

/// A compute program that applies `atomic` to the word at offset 0 with `Limit` as the operand,
/// then writes the old word it returned at offset 4. It is the code the translator produces for
/// ATOM.E.INC or ATOM.E.DEC on a 32-bit word, without the surrounding guest instructions.
std::vector<u32> EmitAtomic(IR::Opcode atomic) {
    ObjectPool<IR::Inst> inst_pool{64};
    ObjectPool<IR::Block> block_pool{2};
    IR::Block* const block = block_pool.Create(inst_pool);
    IR::IREmitter ir{*block};
    const IR::Value previous{&*block->PrependNewInst(
        block->end(), atomic, {ir.Imm32(0), ir.Imm32(0), ir.Imm32(Limit)})};
    block->AppendNewInst(IR::Opcode::WriteStorage32, {ir.Imm32(0), ir.Imm32(4), previous});

    IR::Program program;
    program.stage = Stage::Compute;
    program.workgroup_size = {1, 1, 1};
    program.blocks = {block};
    program.post_order_blocks = {block};
    program.syntax_list = {{{.block = block}, IR::AbstractSyntaxNode::Type::Block},
                           {{}, IR::AbstractSyntaxNode::Type::Return}};
    StubEnvironment env;
    Optimization::CollectShaderInfoPass(env, program);
    program.info.storage_buffers_descriptors = {{0, 0, 1, true}};

    Profile profile{};
    profile.supported_spirv = 0x00010300;
    Backend::Bindings bindings;
    return Backend::SPIRV::EmitSPIRV(profile, {}, program, bindings);
}

struct Results {
    u32 memory;
    u32 returned;
};

/// One compute pipeline over a host-visible storage buffer at set 0, binding 0, so that a case
/// can seed the buffer, run one invocation, and read both words back.
class Runner {
public:
    explicit Runner(const Vulkan::Device& device, std::span<const u32> code)
        : logical{device.GetLogical()}, queue{device.GetGraphicsQueue()},
          dispatch_loader{device.GetDispatchLoader()}, allocator{device} {
        module = logical.CreateShaderModule(VkShaderModuleCreateInfo{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .codeSize = static_cast<std::size_t>(code.size()) * sizeof(u32),
            .pCode = code.data(),
        });
        const VkDescriptorSetLayoutBinding binding{
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        };
        set_layout = logical.CreateDescriptorSetLayout(VkDescriptorSetLayoutCreateInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .bindingCount = 1,
            .pBindings = &binding,
        });
        const VkDescriptorSetLayout set_layout_handle = *set_layout;
        layout = logical.CreatePipelineLayout(VkPipelineLayoutCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .setLayoutCount = 1,
            .pSetLayouts = &set_layout_handle,
            .pushConstantRangeCount = 0,
            .pPushConstantRanges = nullptr,
        });
        pipeline = logical.CreateComputePipeline(VkComputePipelineCreateInfo{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = *module,
                .pName = "main",
                .pSpecializationInfo = nullptr,
            },
            .layout = *layout,
            .basePipelineHandle = VK_NULL_HANDLE,
            .basePipelineIndex = 0,
        });
        const VkDescriptorPoolSize pool_size{
            .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
        };
        pool = logical.CreateDescriptorPool(VkDescriptorPoolCreateInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext = nullptr,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 1,
            .poolSizeCount = 1,
            .pPoolSizes = &pool_size,
        });
        sets = pool.Allocate(VkDescriptorSetAllocateInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext = nullptr,
            .descriptorPool = *pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &set_layout_handle,
        });
        buffer = allocator.CreateBuffer(
            VkBufferCreateInfo{
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .size = BufferWords * sizeof(u32),
                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
            },
            Vulkan::MemoryUsage::Download);
        const VkDescriptorBufferInfo buffer_info{
            .buffer = *buffer,
            .offset = 0,
            .range = VK_WHOLE_SIZE,
        };
        const VkWriteDescriptorSet write{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,
            .dstSet = sets[0],
            .dstBinding = 0,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pImageInfo = nullptr,
            .pBufferInfo = &buffer_info,
            .pTexelBufferView = nullptr,
        };
        logical.UpdateDescriptorSets(write, {});
        command_pool = logical.CreateCommandPool(VkCommandPoolCreateInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .queueFamilyIndex = device.GetGraphicsFamily(),
        });
        fence = logical.CreateFence(VkFenceCreateInfo{
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
        });
    }

    /// Seeds the counter, runs one invocation, and returns the counter and the old word.
    Results Run(u32 counter) {
        std::array<u32, BufferWords> words{};
        words[0] = counter;
        words[1] = 0xDEADBEEFU;
        std::memcpy(buffer.Mapped().data(), words.data(), sizeof(words));
        buffer.Flush();

        const auto command_buffers = command_pool.Allocate(1);
        const Vulkan::vk::CommandBuffer command_buffer{command_buffers[0], dispatch_loader};
        command_buffer.Begin(VkCommandBufferBeginInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo = nullptr,
        });
        command_buffer.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
        command_buffer.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, sets[0], {});
        command_buffer.Dispatch(1, 1, 1);
        const VkMemoryBarrier read_results{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        command_buffer.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                       VK_PIPELINE_STAGE_HOST_BIT, 0, read_results);
        command_buffer.End();

        const VkCommandBuffer submitted = *command_buffer;
        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext = nullptr,
            .waitSemaphoreCount = 0,
            .pWaitSemaphores = nullptr,
            .pWaitDstStageMask = nullptr,
            .commandBufferCount = 1,
            .pCommandBuffers = &submitted,
            .signalSemaphoreCount = 0,
            .pSignalSemaphores = nullptr,
        };
        fence.Reset();
        Vulkan::vk::Check(queue.Submit(submit, *fence));
        REQUIRE(fence.Wait() == VK_SUCCESS);

        buffer.Invalidate();
        std::memcpy(words.data(), buffer.Mapped().data(), sizeof(words));
        return {.memory = words[0], .returned = words[1]};
    }

private:
    const Vulkan::vk::Device& logical;
    Vulkan::vk::Queue queue;
    const Vulkan::vk::DeviceDispatch& dispatch_loader;
    Vulkan::vk::ShaderModule module;
    Vulkan::vk::DescriptorSetLayout set_layout;
    Vulkan::vk::PipelineLayout layout;
    Vulkan::vk::Pipeline pipeline;
    Vulkan::vk::DescriptorPool pool;
    Vulkan::vk::DescriptorSets sets;
    Vulkan::MemoryAllocator allocator;
    Vulkan::vk::Buffer buffer;
    Vulkan::vk::CommandPool command_pool;
    Vulkan::vk::Fence fence;
};

} // Anonymous namespace

TEST_CASE("A 32-bit increment and decrement run on the device at zero, at the limit and past it",
          "[shader][maxwell][atomic][vulkan][lavapipe]") {
    VideoCore::Tests::VulkanTestDevice device;
    // The compare-exchange helper takes the buffer pointer as a function argument.
    if (!device.device->IsNonUniformStorageBufferPointerSupported()) {
        SKIP("The device cannot pass a storage buffer pointer to a function");
    }
    Runner increment{*device.device, EmitAtomic(IR::Opcode::StorageAtomicInc32)};
    Runner decrement{*device.device, EmitAtomic(IR::Opcode::StorageAtomicDec32)};

    struct Case {
        u32 counter;
        u32 memory;
        u32 returned;
    };
    // Increment: old >= limit stores 0, else old + 1. Decrement: old == 0 or old > limit stores
    // the limit, else old - 1. Both return the old word.
    const std::array<Case, 3> increment_cases{{
        {.counter = 0, .memory = 1, .returned = 0},
        {.counter = Limit, .memory = 0, .returned = Limit},
        {.counter = Limit + 1, .memory = 0, .returned = Limit + 1},
    }};
    const std::array<Case, 3> decrement_cases{{
        {.counter = 0, .memory = Limit, .returned = 0},
        {.counter = Limit, .memory = Limit - 1, .returned = Limit},
        {.counter = Limit + 1, .memory = Limit, .returned = Limit + 1},
    }};

    for (const Case& expected : increment_cases) {
        CAPTURE(expected.counter);
        const Results results = increment.Run(expected.counter);
        CHECK(results.memory == expected.memory);
        CHECK(results.returned == expected.returned);
    }
    for (const Case& expected : decrement_cases) {
        CAPTURE(expected.counter);
        const Results results = decrement.Run(expected.counter);
        CHECK(results.memory == expected.memory);
        CHECK(results.returned == expected.returned);
    }
}
