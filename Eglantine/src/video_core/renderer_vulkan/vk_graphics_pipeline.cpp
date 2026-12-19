// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <bit>
#include "performance.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <span>
#include <vector>

#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>
#include <fmt/format.h>

#include "video_core/gpu_split.h"
#include "video_core/renderer_vulkan/direct_entries.h"
#include "video_core/renderer_vulkan/pipeline_build_failure.h"
#include "video_core/renderer_vulkan/pipeline_build_trace.h"
#include "video_core/renderer_vulkan/pipeline_helper.h"

#include "common/bit_field.h"
#include "common/zstd_compression.h"
#include "core/device_memory_manager.h"
#include "video_core/renderer_vulkan/fast_graphics_pipeline.h"
#include "video_core/renderer_vulkan/maxwell_to_vk.h"
#include "video_core/renderer_vulkan/pipeline_statistics.h"
#include "video_core/renderer_vulkan/vertex_bind_tracker.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_frame_dump.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_pipeline_binaries.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_cache_v2.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/shader_handle_program.h"
#include "video_core/shader_notify.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/gpu_logging/gpu_logging.h"
#include "common/settings.h"
#include "shader_recompiler/exception.h"
#include "video_core/dirty_flags.h"
#include "video_core/nx2.h"
#include "video_core/nx2_back_cache.h"
#include "video_core/nx2_drain_stats.h"
#include "video_core/nx2_draw_state_stats.h"
#include "video_core/nx2_fast_draw.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_profile.h"
#include "video_core/nx2_same_state.h"

#if defined(__clang__) && defined(NDEBUG)
#define LAMBDA_FORCEINLINE __attribute__((always_inline))
#elif defined(_MSC_VER) && defined(NDEBUG)
#define LAMBDA_FORCEINLINE [[msvc::forceinline]]
#else
#define LAMBDA_FORCEINLINE
#endif

namespace Vulkan {

struct SeparateArraySet {
    VkDescriptorSet handle;
    size_t pool;
    std::atomic<u64> tick{};
    std::vector<VkDescriptorImageInfo> images;

    void Use(u64 next) noexcept {
        u64 previous = tick.load(std::memory_order_relaxed);
        while (previous < next &&
               !tick.compare_exchange_weak(previous, next, std::memory_order_relaxed)) {
        }
    }
};

namespace {

/// Large texture handle arrays in constant buffers (Kirby Air Riders binds four 1,024-entry tables
/// of the whole texture set to every draw). Resolving each element costs a guest memory read and a
/// sampler lookup, ~30 us a draw; the tables rarely change between draws. Keyed by what decides
/// the result: the handle bytes, the sampler word, the sampler table and the binding mode.
struct HandleArrayKey {
    GPUVAddr base;
    u32 count;
    u32 size_shift;
    u32 shift_left;
    u32 secondary_shift_left;
    bool has_secondary;
    bool operator==(const HandleArrayKey&) const = default;
};
struct HandleArrayKeyHash {
    size_t operator()(const HandleArrayKey& key) const noexcept {
        u64 h = key.base * 0x9E3779B97F4A7C15ULL;
        h ^= (u64{key.count} << 32 | key.size_shift << 16 | key.shift_left << 8 |
              key.secondary_shift_left << 1 | u64{key.has_secondary}) + 0x632BE59BD9B4E019ULL;
        return static_cast<size_t>(h ^ (h >> 29));
    }
};
struct HandleArrayEntry {
    std::vector<u8> raw;
    std::vector<VideoCommon::ImageViewInOut> views;
    std::vector<VideoCommon::SamplerId> samplers;
    TextureCache::SamplerSnapshot sampler_descriptors;
    const void* memory{};
    const void* sampler_table{};
    u64 sampler_changes{};
    u64 serial{}; ///< Changes whenever the resolved handles do
    u32 secondary{};
    bool via_header_index{};
    bool valid{};
};
constexpr u32 HANDLE_ARRAY_MIN_COUNT = 64;
std::atomic<u64> g_handle_array_serial{};

/// Set 1 of the graphics pipelines (their large texture arrays), by layout and by the serials of
/// the arrays' kept entries: written once, then bound by every draw with the same arrays. A set
/// is freed only once the GPU has passed the last tick that bound it.
class SeparateSetCache {
public:
    std::shared_ptr<SeparateArraySet> Get(
        const Device& device, Scheduler& scheduler, VkDescriptorSetLayout layout,
        std::span<const DescriptorLayoutBuilder::SeparateArray> bindings,
        const SeparateArrayRefs& refs) {
        if (refs.arrays.size() != bindings.size()) {
            LOG_ERROR(Render_Vulkan, "Set 1 has {} arrays, the draw gave {}", bindings.size(),
                      refs.arrays.size());
            return {};
        }
        u64 hash = reinterpret_cast<u64>(layout) * 0x9E3779B97F4A7C15ULL;
        for (const auto& ref : refs.arrays) {
            hash = (hash ^ ref.serial) * 0x100000001B3ULL;
        }
        if (const auto it = sets.find(hash); it != sets.end()) {
            Entry& entry = it->second;
            if (entry.layout == layout && entry.serials.size() == refs.arrays.size() &&
                std::equal(entry.serials.begin(), entry.serials.end(), refs.arrays.begin(),
                           [](u64 serial, const auto& ref) { return serial == ref.serial; })) {
                return entry.set;
            }
            retired.push_back(std::move(entry.set));
            sets.erase(it);
        }
        u32 descriptors{};
        for (size_t i = 0; i < bindings.size(); ++i) {
            if (refs.arrays[i].entries->size() != bindings[i].count) {
                LOG_ERROR(Render_Vulkan, "Set 1 binding {} holds {}, the draw gave {}",
                          bindings[i].binding, bindings[i].count, refs.arrays[i].entries->size());
                return {};
            }
            descriptors += bindings[i].count;
        }
        Collect(scheduler);
        auto set = Allocate(device, layout, descriptors);
        if (!set) {
            return {};
        }
        set->images.reserve(descriptors);
        for (const auto& ref : refs.arrays) {
            for (const DescriptorUpdateEntry& element : *ref.entries) {
                set->images.push_back(element.image);
            }
        }
        Write(device, set->handle, bindings, set->images);
        Entry& entry = sets[hash];
        entry.set = set;
        entry.layout = layout;
        for (const auto& ref : refs.arrays) {
            entry.serials.push_back(ref.serial);
        }
        ++writes_made;
        return set;
    }

    std::shared_ptr<SeparateArraySet> WithFeedback(
        const Device& device, Scheduler& scheduler, VkDescriptorSetLayout layout,
        std::span<const DescriptorLayoutBuilder::SeparateArray> bindings,
        const SeparateArraySet& base, std::span<const std::pair<size_t, VkImageView>> feedback) {
        Collect(scheduler);
        auto set = Allocate(device, layout, static_cast<u32>(base.images.size()));
        if (!set) {
            return {};
        }
        scratch = base.images;
        for (const auto& [index, view] : feedback) {
            scratch[index].imageView = view;
        }
        Write(device, set->handle, bindings, scratch);
        retired.push_back(set);
        ++writes_made;
        return set;
    }

    u64 TakeWrites() noexcept {
        return std::exchange(writes_made, 0);
    }

private:
    struct Entry {
        std::shared_ptr<SeparateArraySet> set;
        VkDescriptorSetLayout layout{};
        boost::container::small_vector<u64, 8> serials;
    };

    static void Write(const Device& device, VkDescriptorSet set,
                      std::span<const DescriptorLayoutBuilder::SeparateArray> bindings,
                      std::span<const VkDescriptorImageInfo> infos) {
        boost::container::small_vector<VkWriteDescriptorSet, 8> writes;
        size_t offset{};
        for (size_t i = 0; i < bindings.size(); ++i) {
            writes.push_back({
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = set,
                .dstBinding = bindings[i].binding,
                .dstArrayElement = 0,
                .descriptorCount = bindings[i].count,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = infos.data() + offset,
                .pBufferInfo = nullptr,
                .pTexelBufferView = nullptr,
            });
            offset += bindings[i].count;
        }
        device.GetLogical().UpdateDescriptorSets(writes, {});
    }

    std::shared_ptr<SeparateArraySet> Allocate(const Device& device, VkDescriptorSetLayout layout,
                                               u32 descriptors) {
        VkDescriptorSetAllocateInfo ai{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext = nullptr,
            .descriptorPool = VK_NULL_HANDLE,
            .descriptorSetCount = 1,
            .pSetLayouts = &layout,
        };
        const auto try_allocate = [&](size_t index) -> std::shared_ptr<SeparateArraySet> {
            ai.descriptorPool = *pools[index];
            const auto set = pools[index].Allocate(ai);
            if (set.IsOutOfPoolMemory()) {
                return {};
            }
            auto result = std::make_shared<SeparateArraySet>();
            result->handle = set[0];
            result->pool = index;
            return result;
        };
        for (size_t i = pools.size(); i != 0; --i) {
            if (auto set = try_allocate(i - 1)) {
                return set;
            }
        }
        constexpr u32 SETS_PER_POOL = 64;
        const VkDescriptorPoolSize size{
            .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = SETS_PER_POOL * (std::max)(descriptors, 4096U),
        };
        pools.push_back(device.GetLogical().CreateDescriptorPool({
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext = nullptr,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = SETS_PER_POOL,
            .poolSizeCount = 1,
            .pPoolSizes = &size,
        }));
        if (auto set = try_allocate(pools.size() - 1)) {
            return set;
        }
        pools.pop_back();
        LOG_ERROR(Render_Vulkan, "Couldn't allocate a set 1 of {} descriptors", descriptors);
        return {};
    }

    /// Frees sets the GPU is done with once there are many.
    void Collect(Scheduler& scheduler) {
        const auto free = [&](const std::shared_ptr<SeparateArraySet>& set) {
            if (set.use_count() != 1 ||
                !scheduler.IsFree(set->tick.load(std::memory_order_relaxed))) {
                return false;
            }
            pools[set->pool].Free(set->handle);
            return true;
        };
        for (size_t i = 0; i < retired.size();) {
            if (free(retired[i])) {
                std::swap(retired[i], retired.back());
                retired.pop_back();
            } else {
                ++i;
            }
        }
        if (sets.size() < 256) {
            return;
        }
        const u64 now = scheduler.CurrentTick();
        std::erase_if(sets, [&](const auto& item) {
            return item.second.set->tick.load(std::memory_order_relaxed) + 8 < now &&
                   free(item.second.set);
        });
    }

    std::unordered_map<u64, Entry> sets;
    std::vector<std::shared_ptr<SeparateArraySet>> retired;
    std::vector<vk::DescriptorPool> pools;
    std::vector<VkDescriptorImageInfo> scratch;
    u64 writes_made{};
};

SeparateSetCache& GetSeparateSetCache(DescriptorPool& pool) {
    std::shared_ptr<void>& storage = pool.SeparateSets();
    if (!storage) {
        storage = std::make_shared<SeparateSetCache>();
    }
    return *static_cast<SeparateSetCache*>(storage.get());
}

u64 NextSeparateDraw() {
    static std::atomic<u64> draw{};
    return draw.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::atomic<u64> g_handle_array_hits{};
std::atomic<u64> g_handle_array_misses{};
std::atomic<u64> g_view_range_hits{};
std::atomic<u64> g_view_range_misses{};

using boost::container::small_vector;
using boost::container::static_vector;
using Shader::ImageBufferDescriptor;
using Shader::Backend::SPIRV::MESH_EMULATION_BASE_OFFSET;
using Shader::Backend::SPIRV::MESH_EMULATION_DRAW_ARGS_OFFSET;
using Shader::Backend::SPIRV::MESH_EMULATION_RENDER_AREA_OFFSET;
using Shader::Backend::SPIRV::MeshEmulationDistributionConstants;
using Shader::Backend::SPIRV::RENDERAREA_LAYOUT_OFFSET;
using Shader::Backend::SPIRV::RESCALING_LAYOUT_DOWN_FACTOR_OFFSET;
using Shader::Backend::SPIRV::RESCALING_LAYOUT_WORDS_OFFSET;
using Tegra::Texture::TexturePair;
using VideoCore::Surface::PixelFormat;
using VideoCore::Surface::PixelFormatFromDepthFormat;
using VideoCore::Surface::PixelFormatFromRenderTargetFormat;

constexpr size_t NUM_STAGES = Maxwell::MaxShaderStage;

// The stage of a program: task and mesh programs sit in the vertex and tessellation slots.
VkShaderStageFlagBits StageFlag(const Shader::Info& info, VkShaderStageFlagBits slot_stage) {
    if (info.is_task) {
        return VK_SHADER_STAGE_TASK_BIT_EXT;
    }
    if (info.is_mesh) {
        return VK_SHADER_STAGE_MESH_BIT_EXT;
    }
    return slot_stage;
}

/// The stage flags MakeBuilder gives the program in slot `index`.
VkShaderStageFlags MakeBuilderStageFlag(const Shader::Info& info, size_t index,
                                        bool mesh_emulation) {
    static constexpr std::array stages{
        VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    // Mesh emulation: the mesh program's resources are read by its compute shader.
    const bool emulated{info.is_mesh || info.is_task};
    return mesh_emulation && emulated
               ? static_cast<VkShaderStageFlags>(VK_SHADER_STAGE_COMPUTE_BIT)
               : static_cast<VkShaderStageFlags>(StageFlag(info, stages.at(index)));
}

DescriptorLayoutBuilder MakeBuilder(const Device& device, std::span<const Shader::Info> infos,
                                    const std::optional<MeshEmulationSetup>& mesh_emulation = {}) {
    DescriptorLayoutBuilder builder{device};
    if (mesh_emulation) {
        builder.EnableMeshEmulation();
    }
    for (size_t index = 0; index < infos.size(); ++index) {
        builder.Add(infos[index], MakeBuilderStageFlag(infos[index], index, mesh_emulation.has_value()));
    }
    if (mesh_emulation) {
        builder.AddMeshEmulationOutput(mesh_emulation->output_binding);
        if (mesh_emulation->has_task) {
            builder.AddMeshEmulationOutput(mesh_emulation->payload_binding);
            builder.AddMeshEmulationOutput(mesh_emulation->offsets_binding);
            builder.AddMeshEmulationOutput(mesh_emulation->args_binding);
        }
    }
    return builder;
}

template <class StencilFace>
VkStencilOpState GetStencilFaceState(const StencilFace& face) {
    return {
        .failOp = MaxwellToVK::StencilOp(face.ActionStencilFail()),
        .passOp = MaxwellToVK::StencilOp(face.ActionDepthPass()),
        .depthFailOp = MaxwellToVK::StencilOp(face.ActionDepthFail()),
        .compareOp = MaxwellToVK::ComparisonOp(face.TestFunc()),
        .compareMask = 0,
        .writeMask = 0,
        .reference = 0,
    };
}

bool SupportsPrimitiveRestart(VkPrimitiveTopology topology) {
    static constexpr std::array unsupported_topologies{
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
        VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
        VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
        // VK_PRIMITIVE_TOPOLOGY_QUAD_LIST_EXT,
    };
    return std::ranges::find(unsupported_topologies, topology) == unsupported_topologies.end();
}

bool IsLine(VkPrimitiveTopology topology) {
    static constexpr std::array line_topologies{
        VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
        // VK_PRIMITIVE_TOPOLOGY_LINE_LOOP_EXT,
    };
    return std::ranges::find(line_topologies, topology) != line_topologies.end();
}

VkViewportSwizzleNV UnpackViewportSwizzle(u16 swizzle) {
    union Swizzle {
        u32 raw;
        BitField<0, 3, Maxwell::ViewportSwizzle> x;
        BitField<4, 3, Maxwell::ViewportSwizzle> y;
        BitField<8, 3, Maxwell::ViewportSwizzle> z;
        BitField<12, 3, Maxwell::ViewportSwizzle> w;
    };
    const Swizzle unpacked{swizzle};
    return VkViewportSwizzleNV{
        .x = MaxwellToVK::ViewportSwizzle(unpacked.x),
        .y = MaxwellToVK::ViewportSwizzle(unpacked.y),
        .z = MaxwellToVK::ViewportSwizzle(unpacked.z),
        .w = MaxwellToVK::ViewportSwizzle(unpacked.w),
    };
}

PixelFormat DecodeFormat(u8 encoded_format) {
    const auto format{static_cast<Tegra::RenderTargetFormat>(encoded_format)};
    if (format == Tegra::RenderTargetFormat::NONE) {
        return PixelFormat::Invalid;
    }
    return PixelFormatFromRenderTargetFormat(format);
}

RenderPassKey MakeRenderPassKey(const FixedPipelineState& state, const Device& device) {
    RenderPassKey key{};
    std::ranges::transform(state.color_formats, key.color_formats.begin(), DecodeFormat);
    if (state.depth_enabled != 0) {
        const auto depth_format{static_cast<Tegra::DepthFormat>(state.depth_format.Value())};
        key.depth_format = PixelFormatFromDepthFormat(depth_format);
    } else {
        key.depth_format = PixelFormat::Invalid;
    }
    key.samples = MaxwellToVK::MsaaMode(state.msaa_mode);
    const bool has_color = std::ranges::any_of(key.color_formats, [](PixelFormat format) {
        return format != PixelFormat::Invalid;
    });
    key.resolve_color =
        key.samples != VK_SAMPLE_COUNT_1_BIT && has_color && device.IsTiler();
    return key;
}

size_t NumAttachments(const FixedPipelineState& state) {
    size_t num{};
    for (size_t index = 0; index < Maxwell::NumRenderTargets; ++index) {
        const auto format{static_cast<Tegra::RenderTargetFormat>(state.color_formats[index])};
        if (format != Tegra::RenderTargetFormat::NONE) {
            num = index + 1;
        }
    }
    return num;
}

template <typename Spec>
bool Passes(const std::array<bool, NUM_STAGES>& stages,
            const std::array<Shader::Info, NUM_STAGES>& stage_infos) {
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (!Spec::enabled_stages[stage] && stages[stage]) {
            return false;
        }
        const auto& info{stage_infos[stage]};
        if constexpr (!Spec::has_storage_buffers) {
            if (!info.storage_buffers_descriptors.empty()) {
                return false;
            }
        }
        if constexpr (!Spec::has_texture_buffers) {
            if (!info.texture_buffer_descriptors.empty()) {
                return false;
            }
        }
        if constexpr (!Spec::has_image_buffers) {
            if (!info.image_buffer_descriptors.empty()) {
                return false;
            }
        }
        if constexpr (!Spec::has_images) {
            if (!info.image_descriptors.empty()) {
                return false;
            }
        }
    }
    return true;
}

using ConfigureFuncPtr = bool (*)(GraphicsPipeline*, bool,
                                  std::optional<GraphicsPipeline::PreparedBinding>*);

template <typename Spec, typename... Specs>
ConfigureFuncPtr FindSpec(const std::array<bool, NUM_STAGES>& stages,
                          const std::array<Shader::Info, NUM_STAGES>& stage_infos) {
    if constexpr (sizeof...(Specs) > 0) {
        if (!Passes<Spec>(stages, stage_infos)) {
            return FindSpec<Specs...>(stages, stage_infos);
        }
    }
    return GraphicsPipeline::MakeConfigureSpecFunc<Spec>();
}

struct SimpleVertexFragmentSpec {
    static constexpr std::array<bool, 5> enabled_stages{true, false, false, false, true};
    static constexpr bool has_storage_buffers = false;
    static constexpr bool has_texture_buffers = false;
    static constexpr bool has_image_buffers = false;
    static constexpr bool has_images = false;
};

struct SimpleVertexSpec {
    static constexpr std::array<bool, 5> enabled_stages{true, false, false, false, false};
    static constexpr bool has_storage_buffers = false;
    static constexpr bool has_texture_buffers = false;
    static constexpr bool has_image_buffers = false;
    static constexpr bool has_images = false;
};

struct SimpleStorageSpec {
    static constexpr std::array<bool, 5> enabled_stages{true, false, false, false, true};
    static constexpr bool has_storage_buffers = true;
    static constexpr bool has_texture_buffers = false;
    static constexpr bool has_image_buffers = false;
    static constexpr bool has_images = false;
};

struct SimpleImageSpec {
    static constexpr std::array<bool, 5> enabled_stages{true, false, false, false, true};
    static constexpr bool has_storage_buffers = false;
    static constexpr bool has_texture_buffers = false;
    static constexpr bool has_image_buffers = false;
    static constexpr bool has_images = true;
};

struct DefaultSpec {
    static constexpr std::array<bool, 5> enabled_stages{true, true, true, true, true};
    static constexpr bool has_storage_buffers = true;
    static constexpr bool has_texture_buffers = true;
    static constexpr bool has_image_buffers = true;
    static constexpr bool has_images = true;
};

ConfigureFuncPtr ConfigureFunc(const std::array<bool, NUM_STAGES>& stages,
                               const std::array<Shader::Info, NUM_STAGES>& infos) {
    return FindSpec<SimpleVertexSpec, SimpleVertexFragmentSpec, SimpleStorageSpec, SimpleImageSpec,
                    DefaultSpec>(stages, infos);
}

std::atomic<std::chrono::nanoseconds::rep> hold_time_ns{};
// EDEN_NX2_TEXTURE_MEMO_VERIFY=1, read once: draws resolved from a memo are also resolved in full
// and compared.
bool TextureMemoVerify() {
    static const bool verify = [] {
        const char* const value = std::getenv("EDEN_NX2_TEXTURE_MEMO_VERIFY");
        return value != nullptr && value[0] == '1';
    }();
    return verify;
}

// EDEN_NX2_DELTA_DESCRIPTORS_VERIFY=1: delta draws resolve their image descriptors as before and
// compare them with the kept ones.
bool DeltaDescriptorsVerify() {
    static const bool verify = [] {
        const char* const value = std::getenv("EDEN_NX2_DELTA_DESCRIPTORS_VERIFY");
        return value != nullptr && value[0] == '1';
    }();
    return verify;
}

// Delta draws on the drawing thread, logged every 10 s with EDEN_NX2_GPU_PROFILE or the verify
// env.
struct DeltaDescriptorStats {
    u64 replayed{};
    u64 pushed{};
    u64 verified{};
    u64 mismatches{};
    std::chrono::steady_clock::time_point next_report{};
} delta_descriptor_stats;

void ReportDeltaDescriptors() {
    DeltaDescriptorStats& stats = delta_descriptor_stats;
    if (((stats.replayed + stats.pushed) & 1023) != 0 ||
        (!VideoCommon::Nx2Profile::Enabled() && !DeltaDescriptorsVerify())) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < stats.next_report) {
        return;
    }
    if (stats.next_report != std::chrono::steady_clock::time_point{}) {
        LOG_INFO(Render_Vulkan,
                 "Delta descriptors in 10 s: {} replayed, {} pushed, {} verified, {} verify "
                 "mismatches",
                 stats.replayed, stats.pushed, stats.verified, stats.mismatches);
    }
    stats = {.next_report = now + std::chrono::seconds{10}};
}

// Texture memo counts, logged every 10 s with EDEN_NX2_GPU_PROFILE or the verify env.
std::atomic<u64> g_memo_hits{};
std::atomic<u64> g_memo_misses{};
std::atomic<u64> g_memo_mismatches{};

// Counters the drawing thread writes: a plain load and store, not a locked add.
void Count(std::atomic<u64>& counter) {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void ReportTextureMemo() {
    if (!VideoCommon::Nx2Profile::Enabled() && !TextureMemoVerify()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    static Clock::time_point next_report{};
    const Clock::time_point now = Clock::now();
    if (now < next_report) {
        return;
    }
    const bool first = next_report == Clock::time_point{};
    next_report = now + std::chrono::seconds{10};
    const u64 hits = g_memo_hits.exchange(0, std::memory_order_relaxed);
    const u64 misses = g_memo_misses.exchange(0, std::memory_order_relaxed);
    if (!first && (hits != 0 || misses != 0)) {
        LOG_INFO(Render_Vulkan,
                 "Texture memo: {} draws resolved from the memo, {} in full in 10 s; {} verify "
                 "mismatches in total",
                 hits, misses, g_memo_mismatches.load(std::memory_order_relaxed));
    }
}
} // Anonymous namespace

std::chrono::nanoseconds GraphicsPipeline::TakeHoldTime() noexcept {
    return std::chrono::nanoseconds{hold_time_ns.exchange(0, std::memory_order::relaxed)};
}

std::pair<u64, u64> GraphicsPipeline::TakeTextureMemoCounts() noexcept {
    return {g_memo_hits.exchange(0, std::memory_order_relaxed),
            g_memo_misses.exchange(0, std::memory_order_relaxed)};
}

// TODO(crueter): This is the worst-formatted code I have EVER seen
GraphicsPipeline::GraphicsPipeline(
    Scheduler& scheduler_, BufferCache& buffer_cache_, TextureCache& texture_cache_,
    vk::PipelineCache& pipeline_cache_, PipelineBinaries* binaries_,
    VideoCore::ShaderNotify* shader_notify,
    const Device& device_, DescriptorPool& descriptor_pool,
    GuestDescriptorQueue& guest_descriptor_queue_, DescriptorBufferRing& descriptor_buffer_ring_,
    const PipelineBuildQueue& build_queue,
    Common::ThreadWorker* fragment_workers,
    PipelineStatistics* pipeline_statistics, RenderPassCache& render_pass_cache,
    const GraphicsPipelineCacheKey& key_, std::array<std::vector<u32>, NUM_STAGES> stages,
    const std::array<const Shader::Info*, NUM_STAGES>& infos,
    std::function<std::array<std::vector<u32>, NUM_STAGES>()> emit_stages,
    std::optional<MeshEmulationSetup> mesh_emulation_)
    : key{key_}, device{device_}, texture_cache{texture_cache_}, buffer_cache{buffer_cache_},
      pipeline_cache(pipeline_cache_), binaries{binaries_}, scheduler{scheduler_},
      guest_descriptor_queue{guest_descriptor_queue_},
      descriptor_buffer_ring{descriptor_buffer_ring_}, spirv{std::move(stages)},
      worker_only_build{build_queue.jobs && static_cast<bool>(emit_stages)},
      mesh_emulation{std::move(mesh_emulation_)} {
    if (shader_notify) {
        shader_notify->MarkShaderBuilding();
    }
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        const Shader::Info* const info{infos[stage]};
        if (!info) {
            continue;
        }
        stage_infos[stage] = *info;
        enabled_uniform_buffer_masks[stage] = info->constant_buffer_mask;
        std::ranges::copy(info->constant_buffer_used_sizes, uniform_buffer_sizes[stage].begin());
        num_image_elements += Shader::NumDescriptors(info->texture_buffer_descriptors);
        num_image_elements += Shader::NumDescriptors(info->image_buffer_descriptors);
        num_textures += Shader::NumDescriptors(info->texture_descriptors);
        num_image_elements += Shader::NumDescriptors(info->texture_descriptors);
        num_image_elements += Shader::NumDescriptors(info->image_descriptors);
        num_descriptor_entries += NumDescriptorEntries(*info);
        num_buffer_entries +=
            static_cast<u32>(std::popcount(info->constant_buffer_mask)) +
            Shader::NumDescriptors(info->storage_buffers_descriptors) +
            Shader::NumDescriptors(info->texture_buffer_descriptors) +
            Shader::NumDescriptors(info->image_buffer_descriptors);
        u32& handles = handle_cbufs[stage];
        const auto add = [&handles, this](const auto& descriptors) {
            for (const auto& desc : descriptors) {
                if constexpr (requires { desc.handle_program; }) {
                    if (desc.handle_program != ~0U) {
                        handles = ~0U;
                        back_has_indirect_reads = true;
                    }
                }
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(desc)>,
                                             Shader::StorageBufferDescriptor>) {
                    if (desc.indirect_offset != ~0U) {
                        back_has_indirect_reads = true;
                    }
                }
                if constexpr (requires { desc.secondary_cbuf_index; }) {
                    if (desc.has_secondary) {
                        handles |=
                            desc.secondary_cbuf_index < 32 ? 1U << desc.secondary_cbuf_index : ~0U;
                    }
                }
                handles |= desc.cbuf_index < 32 ? 1U << desc.cbuf_index : ~0U;
            }
        };
        add(info->storage_buffers_descriptors);
        add(info->texture_buffer_descriptors);
        add(info->image_buffer_descriptors);
        add(info->texture_descriptors);
        add(info->image_descriptors);
    }
    fragment_has_color0_output = stage_infos[NUM_STAGES - 1].stores_frag_color[0];
    if (!IsMeshPipeline() && !mesh_emulation) {
        for (size_t index = 0; index < Maxwell::NumVertexAttributes; ++index) {
            if (!stage_infos[0].loads.Generic(index)) {
                continue;
            }
            vertex_generic_loads |= 1U << index;
            const auto& attribute = key.state.attributes[index];
            if (!key.state.dynamic_vertex_input && attribute.enabled) {
                static_vertex_reads |= 1U << attribute.buffer;
            }
        }
    }
    on_far_plane = infos[0] && infos[0]->position_on_far_plane && !infos[1] && !infos[2] &&
                   !infos[3] && key.state.extended_dynamic_state_2 != 0;
    // The guest leaves render target components the fragment shader doesn't output untouched,
    // while Vulkan writes undefined values to them (AMD writes garbage), so they are masked out.
    for (size_t rt = 0; rt < Maxwell::NumRenderTargets; ++rt) {
        color_output_mask |= u32{stage_infos[NUM_STAGES - 1].frag_color_components[rt]}
                             << (rt * 4);
    }
    const auto any_written = [](const auto& descriptors) {
        return std::ranges::any_of(descriptors, [](const auto& desc) { return desc.is_written; });
    };
    writes_storage = std::ranges::any_of(stage_infos, [&](const Shader::Info& info) {
        return info.stores_global_memory || any_written(info.storage_buffers_descriptors) ||
               any_written(info.image_descriptors) || any_written(info.image_buffer_descriptors);
    });
    texture_memo_eligible = std::ranges::all_of(stage_infos, [](const Shader::Info& info) {
        return info.texture_buffer_descriptors.empty() && info.image_buffer_descriptors.empty() &&
               info.image_descriptors.empty() &&
               std::ranges::all_of(info.texture_descriptors, [](const auto& desc) {
                   return desc.handle_program == ~0U && !desc.has_secondary;
               });
    });
    writes_images = std::ranges::any_of(stage_infos, [&](const Shader::Info& info) {
        return any_written(info.image_descriptors) || any_written(info.image_buffer_descriptors);
    });
    const auto block = [&](DeltaBlocker blocker) {
        if (delta_blocker == DeltaBlocker::None) {
            delta_blocker = blocker;
        }
    };
    if (writes_images) {
        block(DeltaBlocker::WritesImages);
    }
    if (IsMeshPipeline()) {
        block(DeltaBlocker::Mesh);
    }
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        const Shader::Info& info = stage_infos[stage];
        u32& handles = handle_constant_buffers[stage];
        auto& ranges = handle_ranges[stage];
        std::array<boost::container::small_vector<std::pair<u32, u32>, 8>,
                   Tegra::Engines::Maxwell3D::Regs::MaxConstBuffers>
            words;
        const auto add_range = [&](u32 slot, u32 begin, u32 end) {
            handles |= 1U << slot;
            auto& range = ranges[slot];
            range = range.first == range.second
                        ? std::pair{begin, end}
                        : std::pair{(std::min)(range.first, begin), (std::max)(range.second, end)};
            words[slot].emplace_back(begin, end);
        };
        // The words read_handle reads. Handles computed at draw time neither block delta draws
        // nor take part: ComputedHandlesChanged evaluates them again for each delta draw, from
        // the constant buffers bound and the data in memory then.
        const auto add = [&](const auto& desc) {
            if (desc.handle_program != ~0U) {
                return;
            }
            // Each element's word on its own: strided arrays leave words between the handles.
            for (u32 index = 0; index < desc.count; ++index) {
                // Read as a storage buffer address: the texture is the null one (ConfigureImpl).
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(desc)>,
                                             Shader::TextureDescriptor>) {
                    if (VideoCommon::HandleIsStoragePointer(info, desc, index)) {
                        continue;
                    }
                }
                const u32 offset = desc.cbuf_offset + (index << desc.size_shift);
                add_range(desc.cbuf_index, offset, offset + 4);
            }
            if constexpr (requires { desc.has_secondary; }) {
                if (desc.has_secondary) {
                    add_range(desc.secondary_cbuf_index, desc.secondary_cbuf_offset,
                              desc.secondary_cbuf_offset + 4);
                }
            }
        };
        for (const auto& desc : info.texture_buffer_descriptors) {
            add(desc);
        }
        for (const auto& desc : info.image_buffer_descriptors) {
            add(desc);
        }
        for (const auto& desc : info.texture_descriptors) {
            add(desc);
        }
        stage_texture_ptr_base[stage] = static_cast<u32>(texture_is_storage_ptr.size());
        for (const auto& desc : info.texture_descriptors) {
            for (u32 index = 0; index < desc.count; ++index) {
                const bool is_ptr = VideoCommon::HandleIsStoragePointer(info, desc, index);
                texture_is_storage_ptr.push_back(is_ptr ? u8{1} : u8{0});
                any_texture_is_storage_ptr |= is_ptr;
            }
        }
        for (const auto& desc : info.image_descriptors) {
            add(desc);
        }
        for (u32 slot = 0; slot < words.size(); ++slot) {
            auto& list = words[slot];
            std::ranges::sort(list);
            const size_t first = handle_words.size();
            for (const auto& range : list) {
                if (handle_words.size() != first && range.first <= handle_words.back().second) {
                    handle_words.back().second = (std::max)(handle_words.back().second, range.second);
                } else {
                    handle_words.push_back(range);
                }
            }
            handle_word_index[stage][slot] = {static_cast<u16>(first),
                                              static_cast<u16>(handle_words.size() - first)};
        }
    }

    // EDEN_NX2_PORT_DEFERRED_RENDER (#38): exact cbuf spans and SSBO bindings that texture and
    // image handle evaluation reads. The back snapshots these spans into the render inline ring.
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (infos[stage] == nullptr) {
            continue;
        }
        const Shader::Info& info{stage_infos[stage]};
        stages_present_mask |= static_cast<u8>(1U << stage);
        if (!info.storage_buffers_descriptors.empty()) {
            handle_ssbo_stages_mask |= static_cast<u8>(1U << stage);
        }
        const auto add_ho_cbuf = [&](u32 index, u32 begin, u32 end) {
            if (index >= Tegra::Engines::Maxwell3D::Regs::MaxConstBuffers) {
                return;
            }
            handle_only_cbufs[stage] |= 1U << index;
            auto& range = handle_only_cbuf_ranges[stage][index];
            if (range.first == 0 && range.second == 0) {
                range = {begin, end};
            } else {
                range.first = (std::min)(range.first, begin);
                range.second = (std::max)(range.second, end);
            }
        };
        const auto add_ho_descs = [&](const auto& descriptors) {
            for (const auto& desc : descriptors) {
                if constexpr (requires { desc.handle_program; }) {
                    if (desc.handle_program != ~0U) {
                        if (desc.handle_program < info.handle_programs.size()) {
                            const auto& code = info.handle_programs[desc.handle_program];
                            Shader::ForEachHandleProgramCbuf(code, add_ho_cbuf);
                            Shader::ForEachHandleProgramStorage(code, [&](u32 binding) {
                                if (binding < info.storage_buffers_descriptors.size()) {
                                    const auto& sd = info.storage_buffers_descriptors[binding];
                                    add_ho_cbuf(sd.cbuf_index, sd.cbuf_offset,
                                                sd.cbuf_offset + 16);
                                    if (sd.indirect_offset != ~0U) {
                                        handle_has_indirect_ssbo_ptr = true;
                                    }
                                } else {
                                    handle_has_indirect_ssbo_ptr = true;
                                }
                            });
                        } else {
                            handle_has_indirect_ssbo_ptr = true;
                        }
                        continue;
                    }
                }
                if constexpr (requires { desc.secondary_cbuf_index; }) {
                    if (desc.has_secondary) {
                        add_ho_cbuf(desc.secondary_cbuf_index, desc.secondary_cbuf_offset,
                                    desc.secondary_cbuf_offset + 4);
                    }
                }
                const u32 end_off =
                    desc.cbuf_offset +
                    (desc.count > 0 ? ((desc.count - 1) << desc.size_shift) + 4 : 4);
                add_ho_cbuf(desc.cbuf_index, desc.cbuf_offset, end_off);
            }
        };
        add_ho_descs(info.texture_descriptors);
        add_ho_descs(info.image_descriptors);
        if ((handle_only_cbufs[stage] &
             ((1U << Tegra::Engines::Maxwell3D::Regs::MaxConstBuffers) - 1)) != 0) {
            handle_cbuf_stages_mask |= static_cast<u8>(1U << stage);
        }
    }

    DescriptorLayoutBuilder builder{MakeBuilder(device, stage_infos, mesh_emulation)};
    separate_arrays.assign(builder.SeparateArrays().begin(), builder.SeparateArrays().end());
    if (!separate_arrays.empty()) {
        for (const auto& array : separate_arrays) {
            num_descriptor_entries -= array.count;
        }
        const bool separates = UsesSeparateTextureArrays(device);
        for (size_t index = 0; index < NUM_STAGES; ++index) {
            stage_separates[index] =
                separates && StageSeparatesTextureArrays(MakeBuilderStageFlag(
                                 stage_infos[index], index, mesh_emulation.has_value()));
        }
    }
    // Mesh emulation binds one descriptor set to both the compute dispatch and the draw.
    uses_push_descriptor = !mesh_emulation && builder.CanUsePushDescriptor();
    // Descriptor buffers can't be mixed with set 1, a set.
    uses_descriptor_buffer = !mesh_emulation && separate_arrays.empty() &&
                             builder.CanUseDescriptorBuffer() && descriptor_buffer_ring.IsValid();
    // After every stage's descriptors: the output buffer, then with a task program its payload,
    // offset and map buffers.
    const u32 emulation_buffers{mesh_emulation ? (mesh_emulation->has_task ? 4U : 1U) : 0U};
    separate_pool = &descriptor_pool;
    PipelineLayoutCache& layouts{descriptor_pool.LayoutCache()};
    const PipelineLayoutCache::Entry* layout{
        &builder.GetLayouts(layouts, uses_push_descriptor, uses_descriptor_buffer)};
    if (uses_descriptor_buffer) {
        descriptor_buffer_layout = builder.MakeDescriptorBufferLayout(*layout->set);
        if (!descriptor_buffer_ring.CanAllocate(descriptor_buffer_layout.size)) {
            LOG_WARNING(Render_Vulkan,
                        "Graphics pipeline {:016X} needs {} descriptor bytes per draw, falling back "
                        "to sets",
                        key.Hash(), descriptor_buffer_layout.size);
            uses_descriptor_buffer = false;
            descriptor_buffer_layout = {};
            layout = &builder.GetLayouts(layouts, uses_push_descriptor);
        }
    }
    descriptor_set_layout = *layout->set;
    separate_set_layout = *layout->separate_set;
    pipeline_layout = *layout->pipeline;

    const VkDescriptorSetLayout set_layout{descriptor_set_layout};
    if (!uses_descriptor_buffer) {
        descriptor_update_template =
            builder.CreateTemplate(set_layout, pipeline_layout, uses_push_descriptor);
        if (!uses_push_descriptor && mesh_emulation) {
            // The set also holds the emulation's buffers.
            std::array<Shader::Info, NUM_STAGES + 1> bank_infos{};
            std::ranges::copy(stage_infos, bank_infos.begin());
            bank_infos.back().storage_buffers_descriptors.push_back({
                .cbuf_index = 0,
                .cbuf_offset = 0,
                .count = emulation_buffers,
                .is_written = true,
            });
            descriptor_allocator = descriptor_pool.Allocator(device, scheduler, set_layout,
                                                             bank_infos,
                                                             builder.UsesUpdateAfterBindPool());
            if (mesh_emulation->has_task) {
                // The distribution pass: payload, offsets, map and arguments, plus its push
                // constants (Shader::Backend::SPIRV::MeshEmulationDistributionConstants).
                std::array<VkDescriptorSetLayoutBinding, 4> bindings{};
                for (u32 binding = 0; binding < bindings.size(); ++binding) {
                    bindings[binding] = {
                        .binding = binding,
                        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                        .descriptorCount = 1,
                        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                        .pImmutableSamplers = nullptr,
                    };
                }
                distribution_set_layout = device.GetLogical().CreateDescriptorSetLayout({
                    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .bindingCount = static_cast<u32>(bindings.size()),
                    .pBindings = bindings.data(),
                });
                const VkDescriptorSetLayout distribution_set{*distribution_set_layout};
                const VkPushConstantRange range{
                    .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                    .offset = 0,
                    .size = sizeof(Shader::Backend::SPIRV::MeshEmulationDistributionConstants),
                };
                distribution_layout = device.GetLogical().CreatePipelineLayout({
                    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .setLayoutCount = 1,
                    .pSetLayouts = &distribution_set,
                    .pushConstantRangeCount = 1,
                    .pPushConstantRanges = &range,
                });
                distribution_allocator = descriptor_pool.Allocator(
                    device, scheduler, distribution_set, DescriptorBankInfo{
                                                             .storage_buffers = 4,
                                                             .score = 4,
                                                         });
            }
        } else if (!uses_push_descriptor) {
            descriptor_allocator = descriptor_pool.Allocator(device, scheduler, set_layout,
                                                             stage_infos,
                                                             builder.UsesUpdateAfterBindPool());
        }
    }

    // Shader cache v2: the emission is the CPU stage of the build's job.
    std::function<void()> emit;
    if (build_queue.jobs && emit_stages) {
        emit = [this, emit_stages = std::exchange(emit_stages, {})] {
            try {
                spirv = emit_stages();
            } catch (const Shader::Exception& exception) {
                LOG_ERROR(Render_Vulkan, "Graphics pipeline {:016x}: {}", key.Hash(),
                          exception.what());
                throw;
            }
        };
    }
    // The build counts as complete once its task is released, run or not: one dropped before it
    // ran (a failed emission, a queued build cancelled with its pipeline) is balanced too.
    struct CompleteOnRelease {
        explicit CompleteOnRelease(VideoCore::ShaderNotify& notify_) : notify{notify_} {}
        ~CompleteOnRelease() {
            notify.MarkShaderComplete();
        }
        VideoCore::ShaderNotify& notify;
    };
    auto func{[this, &render_pass_cache, pipeline_statistics, fragment_workers,
                complete = shader_notify ? std::make_shared<CompleteOnRelease>(*shader_notify)
                                         : nullptr,
                emit_stages = std::move(emit_stages)] {
        const auto begin = std::chrono::steady_clock::now();
        // (EglantinePS5) EDEN_PIPELINE_FAIL_MEMO=1: a key whose build gave up with memory to spare
        // (RecoverForPipelineRetry) fails here, and the driver is not called for it again.
        if (PipelineBuildKnownToFail(static_cast<u64>(key.Hash()))) {
            throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
        }
        try {
            if (emit_stages) {
                spirv = emit_stages();
            }
            for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
                if (spirv[stage].empty()) {
                    continue;
                }
                spv_modules[stage] =
                    BuildGuestShader(device, spirv[stage], key.unique_hashes[stage + 1]);
            }
            const VkRenderPass render_pass{render_pass_cache.Get(MakeRenderPassKey(key.state, device))};
            Validate();
            // The driver fails a build whose shader it could not make (#15). On the console
            // memory is asked back and the build runs again, before the pipeline counts as
            // failed and its draws are dropped (mesh emulation: doors and props).
            // EDEN_PIPELINE_FAIL_MEMO=1: a try that fails with memory to spare asks for none
            // (tries_with_room counts those of this build).
            unsigned tries_with_room = 0;
            for (unsigned attempt = 0;; ++attempt) {
                try {
                    MakePipeline(render_pass, fragment_workers);
                    break;
                } catch (const vk::Exception& exception) {
                    if (!RecoverForPipelineRetry(exception.GetResult(), attempt,
                                                 static_cast<u64>(key.Hash()), tries_with_room,
                                                 last_build_stage_mask,
                                                 last_build_vertex_module)) {
                        throw;
                    }
                }
            }
        } catch (const Shader::Exception& exception) {
            LOG_ERROR(Render_Vulkan, "Graphics pipeline {:016x}: {}", key.Hash(), exception.what());
            throw;
        } catch (const vk::Exception& exception) {
            LOG_CRITICAL(Render_Vulkan,
                         "Graphics pipeline build failed: {} (stages: tcs={} tes={} geom={}, "
                         "patch control points {}, device max patch size {})",
                         exception.what(), spv_modules[1] ? 1 : 0, spv_modules[2] ? 1 : 0,
                         spv_modules[3] ? 1 : 0, key.state.patch_control_points_minus_one.Value() + 1,
                         device.GetMaxTessellationPatchSize());
            ReportPipelineBuildFailure(exception.GetResult());
            throw;
        }
        if (pipeline_statistics) {
            pipeline_statistics->Collect(device, *pipeline);
        }
        // Nothing reads the shader modules once the pipeline exists, and the driver keeps a copy
        // of each one's SPIR-V while it lives (title 1: ~1,500 pipelines, 2-5 modules each).
        // Its SPIR-V is kept compressed (about a tenth of it), so that an evicted pipeline is
        // built again without translating its shaders.
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            spv_modules[stage].reset();
            if (!spirv[stage].empty()) {
                kept_spirv[stage] = Common::Compression::CompressDataZSTD(
                    reinterpret_cast<const u8*>(spirv[stage].data()),
                    spirv[stage].size() * sizeof(u32), 1);
                kept_spirv[stage].shrink_to_fit();
                spirv[stage] = std::vector<u32>{};
            }
        }
        if (worker_only_build) {
            const auto elapsed = std::chrono::steady_clock::now() - begin;
            static std::atomic<u32> logged{};
            if (elapsed > std::chrono::milliseconds{100} ||
                (elapsed > std::chrono::milliseconds{2} && logged.fetch_add(1) < 400)) {
                LOG_INFO(Render_Vulkan,
                         "Nx2Perf async_pipelines: {:016x} worker emission and driver build {:.1f} ms",
                         key.Hash(), std::chrono::duration<double, std::milli>(elapsed).count());
            }
        }
    }};
    std::array<bool, NUM_STAGES> present_stages{};
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        present_stages[stage] = infos[stage] != nullptr;
    }
    configure_func = ConfigureFunc(present_stages, stage_infos);
    stages_present = present_stages;
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        const Shader::Info& info{stage_infos[stage]};
        unlend_texel_buffers |=
            !info.texture_buffer_descriptors.empty() || !info.image_buffer_descriptors.empty();
        unlend_images |= !info.image_descriptors.empty();
    }
    build.emplace(build_queue, std::move(func), std::move(emit));
}

void GraphicsPipeline::ConfigureBack(bool is_indexed, BackHalf& half,
                                     GuestDescriptorQueue& capture) {
    namespace Profile = VideoCommon::Nx2Profile;
    configure_gate.Reset();
    configure_sampled_target = false;
    buffer_cache.SetUniformBuffersState(enabled_uniform_buffer_masks, &uniform_buffer_sizes);
    // EDEN_NX2_PORT_GPU_CHANGED and EDEN_NX2_PORT_CUR_DEL (#158): the back cache of Lichii
    // 05c43ff125. Both switches are read once when the pipeline is built and are off by default.
    const bool gpu_changed_on = back_gpu_changed_on;
    const bool cur_del_on = back_cur_del_on;
    const u64 host_serial = gpu_changed_on ? gpu_memory->HostPointerSerial() : 0;
    const u64 deletions = (gpu_changed_on || cur_del_on) ? buffer_cache.BufferDeletions() : 0;
    const u64 ext_cpu_serial = gpu_changed_on ? buffer_cache.ExternalCpuDirtySerial() : 0;
    const u64 tracked_write_serial = gpu_changed_on ? buffer_cache.TrackedWriteSerial() : 0;
    const u64 gpu_serial = gpu_changed_on ? buffer_cache.GpuDirtySerial() : 0;
    const u64 sync_serial = gpu_changed_on ? VideoCommon::Nx2FastDraw::SyncSerial() : 0;
    const void* const channel_id = gpu_changed_on ? buffer_cache.CurrentChannel() : nullptr;
    const bool deferred_render = VideoCore::PortSwitches::DeferredRender();
    const u64 inline_ring_start =
        deferred_render ? buffer_cache.runtime.InlineRingWritePos() : 0;
    half.channel_id =
        deferred_render ? static_cast<u64>(reinterpret_cast<uintptr_t>(buffer_cache.CurrentChannel()))
                        : 0;
    half.handles_deferred = false;
    half.inline_cbuf_count = 0;
    half.inline_ring_end = 0;
    half.stream_uniforms.clear();
    bool cache_hit = false;
    if (gpu_changed_on && back_cache.valid && back_cache.engine == maxwell3d &&
        back_cache.memory == gpu_memory && back_cache.channel_id == channel_id &&
        back_cache.host_serial == host_serial && back_cache.deletions == deletions &&
        back_cache.ext_cpu_serial == ext_cpu_serial && back_cache.sync_serial == sync_serial &&
        (!back_has_indirect_reads || !buffer_cache.runtime.Nx2Slots().HasOwed())) {
        const bool gpu_changed = VideoCommon::Nx2BackCache::GpuChanged(
            gpu_changed_on, back_cache.gpu_serial, gpu_serial);
        const bool no_tracked_writes = back_cache.tracked_write_serial == tracked_write_serial;
        if (VideoCommon::Nx2BackCache::CanCheckIndirect(back_has_indirect_reads, gpu_changed,
                                                        no_tracked_writes)) {
            cache_hit = true;
            for (const auto& snap : back_cache.cbufs) {
                const auto& cbuf =
                    maxwell3d->state.shader_stages[snap.stage].const_buffers[snap.slot];
                const VideoCommon::Nx2BackCache::CbufCurrent cur{
                    .enabled = cbuf.enabled,
                    .address = cbuf.address,
                    .size = cbuf.size,
                };
                if (!VideoCommon::Nx2BackCache::CbufStillHolds(
                        snap, cur, gpu_changed, no_tracked_writes,
                        [](DAddr dev_addr, u64 size) {
                            return Tegra::Nx2MayBeGpuWritten(dev_addr, size);
                        },
                        [&](DAddr dev_addr, u64 size) {
                            return buffer_cache.CleanSince(ext_cpu_serial,
                                                           back_cache.tracked_write_serial,
                                                           dev_addr, size);
                        })) {
                    cache_hit = false;
                    break;
                }
            }
        }
    }
    if (cache_hit) {
        if (num_image_elements != 0) {
            half.handles.resize(num_image_elements, boost::container::default_init);
            std::memcpy(half.handles.data(), back_cache.handles.data(),
                        num_image_elements * sizeof(u32));
        }
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            const Shader::Info& info{stage_infos[stage]};
            buffer_cache.UnbindGraphicsStorageBuffers(stage);
            size_t ssbo_index{};
            for (const auto& desc : info.storage_buffers_descriptors) {
                ASSERT(desc.count == 1);
                buffer_cache.BindGraphicsStorageBuffer(stage, ssbo_index, desc.cbuf_index,
                                                       desc.cbuf_offset, desc.is_written,
                                                       desc.indirect_offset);
                ++ssbo_index;
            }
        }
        back_cache.gpu_serial = gpu_serial;
        back_cache.tracked_write_serial = tracked_write_serial;
    } else {
        bool handles_deferred = false;
        if (deferred_render && num_image_elements != 0 && handle_ssbo_stages_mask == 0 &&
            !handle_has_indirect_ssbo_ptr && buffer_cache.runtime.HasRenderUniformPool()) {
            // Always snapshot handle cbuf bytes on GPUBack into render_inline_ring so GPURender
            // never races with guest CPU writes to dynamic cbufs after the back fence releases.
            handles_deferred = true;
            static constexpr u32 MaxInlineHandleCbufBytes = 4096;
            for (u32 sm = handle_cbuf_stages_mask; sm != 0 && handles_deferred; sm &= sm - 1) {
                const size_t stage = static_cast<size_t>(std::countr_zero(sm));
                constexpr u32 max_slots = Tegra::Engines::Maxwell3D::Regs::MaxConstBuffers;
                const u32 mask = handle_only_cbufs[stage] & ((1U << max_slots) - 1);
                const auto& cbufs = maxwell3d->state.shader_stages[stage].const_buffers;
                for (u32 bits = mask; bits != 0 && handles_deferred; bits &= bits - 1) {
                    const u32 slot = static_cast<u32>(std::countr_zero(bits));
                    const auto& cbuf = cbufs[slot];
                    if (!cbuf.enabled || cbuf.size == 0) {
                        continue;
                    }
                    const auto [r_begin, r_end] = handle_only_cbuf_ranges[stage][slot];
                    const u32 w_begin = (r_begin < r_end && r_begin < cbuf.size) ? r_begin : 0;
                    const u32 w_end = (r_begin < r_end) ? (std::min)(r_end, cbuf.size) : cbuf.size;
                    const u32 watch_size = w_end > w_begin ? (w_end - w_begin) : 0;
                    if (watch_size == 0) {
                        continue;
                    }
                    if (watch_size > MaxInlineHandleCbufBytes ||
                        half.inline_cbuf_count >= half.inline_cbuf_slices.size()) {
                        handles_deferred = false;
                        break;
                    }
                    const GPUVAddr slice_begin = cbuf.address + w_begin;
                    const GPUVAddr slice_end = slice_begin + watch_size;
                    bool already_inlined = false;
                    for (u8 si = 0; si < half.inline_cbuf_count; ++si) {
                        const auto& s = half.inline_cbuf_slices[si];
                        if (slice_begin >= s.gpu_begin && slice_end <= s.gpu_begin + s.size) {
                            already_inlined = true;
                            break;
                        }
                    }
                    if (already_inlined) {
                        continue;
                    }
                    const u32 first_page_off =
                        static_cast<u32>(slice_begin & Core::DEVICE_PAGEMASK);
                    if (watch_size <= Core::DEVICE_PAGESIZE - first_page_off) [[likely]] {
                        const auto dev_page = gpu_memory->GpuToCpuAddress(slice_begin & ~GPUVAddr{0xfff});
                        if (!dev_page) [[unlikely]] {
                            handles_deferred = false;
                            break;
                        }
                        const DAddr dev_addr = *dev_page + first_page_off;
                        if (Tegra::Nx2MayBeGpuWritten(dev_addr, watch_size) ||
                            buffer_cache.Nx2OwesForRender(dev_addr, watch_size)) {
                            handles_deferred = false;
                            break;
                        }
                        const u8* const host_ptr = buffer_cache.GetDevicePointer(dev_addr);
                        if (!host_ptr) [[unlikely]] {
                            handles_deferred = false;
                            break;
                        }
                        const auto [alloc_dst, ring_offset] =
                            buffer_cache.runtime.AllocRenderInline(watch_size);
                        if (alloc_dst == nullptr) [[unlikely]] {
                            handles_deferred = false;
                            break;
                        }
                        std::memcpy(alloc_dst, host_ptr, watch_size);
                        half.inline_cbuf_slices[half.inline_cbuf_count++] =
                            BackHalf::InlineCbufSlice{slice_begin, watch_size, ring_offset};
                        continue;
                    }
                    const auto [alloc_dst, ring_offset] =
                        buffer_cache.runtime.AllocRenderInline(watch_size);
                    if (alloc_dst == nullptr) {
                        handles_deferred = false;
                        break;
                    }
                    u8* dst = alloc_dst;
                    GPUVAddr cur = slice_begin;
                    u32 remaining = watch_size;
                    while (remaining > 0) {
                        const u32 page_off = static_cast<u32>(cur & Core::DEVICE_PAGEMASK);
                        const u32 chunk = (std::min)(
                            remaining, static_cast<u32>(Core::DEVICE_PAGESIZE - page_off));
                        const auto dev_page =
                            gpu_memory->GpuToCpuAddress(cur & ~GPUVAddr{0xfff});
                        if (!dev_page) {
                            handles_deferred = false;
                            break;
                        }
                        const DAddr dev_addr = *dev_page + page_off;
                        if (Tegra::Nx2MayBeGpuWritten(dev_addr, chunk) ||
                            buffer_cache.Nx2OwesForRender(dev_addr, chunk)) {
                            handles_deferred = false;
                            break;
                        }
                        const u8* const host_ptr = buffer_cache.GetDevicePointer(dev_addr);
                        if (!host_ptr) {
                            handles_deferred = false;
                            break;
                        }
                        std::memcpy(dst, host_ptr, chunk);
                        dst += chunk;
                        cur += chunk;
                        remaining -= chunk;
                    }
                    if (!handles_deferred) {
                        break;
                    }
                    half.inline_cbuf_slices[half.inline_cbuf_count++] =
                        BackHalf::InlineCbufSlice{slice_begin, watch_size, ring_offset};
                }
            }
            if (!handles_deferred) {
                half.inline_cbuf_count = 0;
            } else {
                half.handles_deferred = true;
            }
        }
        if (!handles_deferred) {
        Profile::Scope scope{Profile::Zone::ReadHandles};
        // EDEN_NX2_PORT_FRAMEPACING (#46): CanUnlend() guarantees no texel buffers, so
        // num_image_elements equals the number of texture and image handles over all stages. The
        // handles go into a pre-sized array, and the host page pointer outlives the stage loop.
        const bool fp = VideoCore::PortSwitches::FramePacing();
        const bool handle_cache = VideoCore::PortSwitches::HandleCache();
        u32* handle_out = nullptr;
        u32* handle_end = nullptr;
        if (fp) {
            half.handles.resize(num_image_elements, boost::container::default_init);
            handle_out = half.handles.data();
            handle_end = handle_out + num_image_elements;
        }
        // CanUnlend() promises exactly num_image_elements handles. Keep a bounds check anyway, so
        // a change to that promise cannot write past the pre-sized array in a release build.
        const auto put_handle = [&](u32 raw) {
            if (!fp) {
                half.handles.push_back(raw);
                return;
            }
            if (handle_out != handle_end) {
                *handle_out++ = raw;
            }
        };
        // EDEN_NX2_PORT_FRAMEPACING (#46): the base declared the page cache inside the stage
        // loop, so each stage started with an empty cache. The paced path hoists one cache across
        // stages; the unset path builds a fresh cache object per stage, as the base did.
        struct PageCache {
            GPUVAddr gpu_page = ~GPUVAddr{0};
            const u8* host_page = nullptr;
        };
        PageCache shared_page_cache;
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            const Shader::Info& info{stage_infos[stage]};
            buffer_cache.UnbindGraphicsStorageBuffers(stage);
            size_t ssbo_index{};
            for (const auto& desc : info.storage_buffers_descriptors) {
                ASSERT(desc.count == 1);
                buffer_cache.BindGraphicsStorageBuffer(stage, ssbo_index, desc.cbuf_index,
                                                       desc.cbuf_offset, desc.is_written,
                                                       desc.indirect_offset);
                ++ssbo_index;
            }
            const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};
            const auto cbuf_address{[&cbufs](u32 cbuf) -> GPUVAddr {
                return cbuf < cbufs.size() && cbufs[cbuf].enabled ? cbufs[cbuf].address
                                                                  : GPUVAddr{};
            }};
            PageCache stage_page_cache;
            PageCache& page_cache = fp ? shared_page_cache : stage_page_cache;
            const auto read_u32{[&](GPUVAddr addr) -> u32 {
                if (!VideoCore::PortSwitches::Phase9()) [[unlikely]] {
                    return gpu_memory->Read<u32>(addr);
                }
                const GPUVAddr page = addr & ~GPUVAddr{0xfff};
                const u32 offset = static_cast<u32>(addr & 0xfff);
                if (offset <= 0xffc) [[likely]] {
                    if (page != page_cache.gpu_page) {
                        page_cache.gpu_page = page;
                        page_cache.host_page = gpu_memory->GetPointer(page);
                    }
                    if (page_cache.host_page != nullptr) [[likely]] {
                        u32 value;
                        std::memcpy(&value, page_cache.host_page + offset, sizeof(value));
                        return value;
                    }
                }
                return gpu_memory->Read<u32>(addr);
            }};
            const auto storage_base{[&](u32 binding) -> GPUVAddr {
                return VideoCommon::StorageBufferBase(info, binding, *gpu_memory, cbuf_address,
                                                      device.GetStorageBufferAlignment());
            }};
            const auto read_raw{[&](const auto& desc, u32 index) -> u32 {
                if (desc.handle_program != ~0U) {
                    if (handle_cache) {
                        return VideoCommon::EvaluateTextureHandleCached(
                            info, desc.handle_program, cbuf_address, read_u32, storage_base, index);
                    }
                    return VideoCommon::EvaluateTextureHandle(
                        info, desc.handle_program, *gpu_memory, cbuf_address,
                        device.GetStorageBufferAlignment(), index);
                }
                ASSERT(cbufs[desc.cbuf_index].enabled);
                const GPUVAddr addr{cbufs[desc.cbuf_index].address + desc.cbuf_offset +
                                    (index << desc.size_shift)};
                if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&>) {
                    if (desc.has_secondary) {
                        ASSERT(cbufs[desc.secondary_cbuf_index].enabled);
                        const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +
                                                     desc.secondary_cbuf_offset};
                        return (read_u32(addr) << desc.shift_left) |
                               (read_u32(separate_addr) << desc.secondary_shift_left);
                    }
                }
                return read_u32(addr);
            }};
            for (const auto& desc : info.texture_descriptors) {
                if (desc.count > 1 && desc.handle_program != ~0U) {
                    if (handle_cache) {
                        VideoCommon::EvaluateTextureHandlesCached(
                            info, desc.handle_program, cbuf_address, read_u32, storage_base,
                            desc.count, [&](u32, u32 raw) { put_handle(raw); });
                    } else {
                        VideoCommon::EvaluateTextureHandles(
                            info, desc.handle_program, *gpu_memory, cbuf_address,
                            device.GetStorageBufferAlignment(), desc.count,
                            [&](u32, u32 raw) { put_handle(raw); });
                    }
                    continue;
                }
                for (u32 index = 0; index < desc.count; ++index) {
                    const u32 raw = VideoCommon::HandleIsStoragePointer(info, desc, index)
                                        ? 0
                                        : read_raw(desc, index);
                    put_handle(raw);
                }
            }
            for (const auto& desc : info.image_descriptors) {
                for (u32 index = 0; index < desc.count; ++index) {
                    const u32 raw = read_raw(desc, index);
                    put_handle(raw);
                }
            }
        }
        ASSERT(!fp || handle_out == handle_end);
        if (gpu_changed_on) {
            back_cache.cbufs.clear();
            for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
                if (!stages_present[stage]) {
                    continue;
                }
                constexpr u32 max_slots = Tegra::Engines::Maxwell3D::Regs::MaxConstBuffers;
                const u32 mask = handle_cbufs[stage] & ((1U << max_slots) - 1);
                const auto& cbufs = maxwell3d->state.shader_stages[stage].const_buffers;
                for (u32 bits = mask; bits != 0; bits &= bits - 1) {
                    const u32 slot = static_cast<u32>(std::countr_zero(bits));
                    const auto& cbuf = cbufs[slot];
                    const u32 csize = cbuf.enabled ? cbuf.size : 0;
                    const GPUVAddr caddr = cbuf.enabled ? cbuf.address : 0;
                    bool single_page = false;
                    DAddr dev_addr = 0;
                    u32 watch_size = csize;
                    if (csize != 0) {
                        const auto [r_begin, r_end] = handle_ranges[stage][slot];
                        const u32 w_begin = (r_begin < r_end && r_begin < csize) ? r_begin : 0;
                        const u32 w_end = (r_begin < r_end) ? (std::min)(r_end, csize) : csize;
                        watch_size = w_end > w_begin ? (w_end - w_begin) : 0;
                        const GPUVAddr w_addr = caddr + w_begin;
                        if (watch_size == 0) {
                            single_page = true;
                        } else if (watch_size <=
                                   Core::DEVICE_PAGESIZE - (w_addr & Core::DEVICE_PAGEMASK)) {
                            if (const auto dev = gpu_memory->GpuToCpuAddress(w_addr)) {
                                single_page = true;
                                dev_addr = *dev;
                            }
                        }
                    }
                    back_cache.cbufs.push_back(VideoCommon::Nx2BackCache::CbufSnapshot{
                        .stage = static_cast<u8>(stage),
                        .slot = static_cast<u8>(slot),
                        .single_page = single_page,
                        .gpu_addr = caddr,
                        .dev_addr = dev_addr,
                        .size = csize,
                        .watch_size = watch_size,
                    });
                }
            }
            back_cache.handles.resize(num_image_elements, boost::container::default_init);
            if (num_image_elements != 0) {
                std::memcpy(back_cache.handles.data(), half.handles.data(),
                            num_image_elements * sizeof(u32));
            }
            back_cache.engine = maxwell3d;
            back_cache.memory = gpu_memory;
            back_cache.channel_id = channel_id;
            back_cache.host_serial = host_serial;
            back_cache.deletions = deletions;
            back_cache.ext_cpu_serial = ext_cpu_serial;
            back_cache.tracked_write_serial = tracked_write_serial;
            back_cache.gpu_serial = gpu_serial;
            back_cache.sync_serial = sync_serial;
            back_cache.valid = true;
        }
        }
    }
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (stages_present[stage]) {
            buffer_cache.UnbindGraphicsTextureBuffers(stage);
        }
    }
    {
        Profile::Scope scope{Profile::Zone::UpdateBuffers};
        const BufferArena::SideScope side;
        buffer_cache.UpdateGraphicsBuffers(is_indexed);
        buffer_cache.BindHostGeometryBuffers(is_indexed);
    }
    if (gpu_changed_on || cur_del_on) {
        if (cur_del_on) {
            if (const u64 cur_del = VideoCommon::Nx2BackCache::RefreshDeletions(
                    true, deletions, [this] { return buffer_cache.BufferDeletions(); });
                cur_del != deletions) {
                back_cache.deletions = cur_del;
            }
        } else {
            const u64 cur_del = VideoCommon::Nx2BackCache::RefreshDeletions(
                false, deletions, [this] { return buffer_cache.BufferDeletions(); });
            if (cur_del != deletions) {
                back_cache.deletions = cur_del;
            }
        }
    }
    constexpr u32 direct_entry_capacity = DirectEntryCapacity;
    const bool direct_entries = VideoCore::PortSwitches::DirectEntries() &&
                                num_buffer_entries <= direct_entry_capacity;
    if (direct_entries) [[likely]] {
        half.entries.resize(direct_entry_capacity, boost::container::default_init);
        capture.BeginCaptureInto(half.entries.data(), uses_descriptor_buffer);
    } else {
        capture.BeginCapture(uses_descriptor_buffer);
    }
    GuestDescriptorQueue* const queue = buffer_cache.runtime.SwapDescriptorQueue(&capture);
    const bool defer_uniforms = deferred_render && buffer_cache.runtime.HasRenderUniformPool();
    if (defer_uniforms) {
        buffer_cache.SetDeferredUniformsOut(&half.stream_uniforms, true);
    }
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (!stages_present[stage]) {
            continue;
        }
        Profile::Scope scope{Profile::Zone::BindStageBuffers};
        const BufferArena::SideScope side;
        const size_t first = capture.UpdateCount();
        buffer_cache.BindHostStageBuffers(stage);
        half.stage_entries[stage] = static_cast<u16>(capture.UpdateCount() - first);
    }
    if (defer_uniforms) {
        buffer_cache.SetDeferredUniformsOut(nullptr, false);
    }
    if (deferred_render) {
        const u64 inline_ring_now = buffer_cache.runtime.InlineRingWritePos();
        if (inline_ring_now != inline_ring_start) {
            half.inline_ring_end = inline_ring_now;
        }
    }
    buffer_cache.runtime.SwapDescriptorQueue(queue);
    const size_t entry_count = capture.UpdateCount();
    if (direct_entries) [[likely]] {
        ASSERT(entry_count <= direct_entry_capacity);
        half.entries.resize(entry_count, boost::container::default_init);
    } else if (entry_count != 0) {
        static_assert(std::is_trivially_copyable_v<DescriptorUpdateEntry>);
        half.entries.resize(entry_count, boost::container::default_init);
        std::memcpy(half.entries.data(), capture.UpdateData(),
                    entry_count * sizeof(DescriptorUpdateEntry));
    } else {
        // A reused half keeps no update from the previous draw when this one recorded none.
        half.entries.clear();
    }
    if (buffer_cache.any_buffer_uploaded) {
        buffer_cache.runtime.PostCopyBarrier();
        buffer_cache.any_buffer_uploaded = false;
    }
}

bool GraphicsPipeline::ConfigureRender(BackHalf& half,
                                       const Tegra::Engines::Maxwell3D& view) {
    namespace Profile = VideoCommon::Nx2Profile;
    {
        Profile::Scope scope{Profile::Zone::SyncDescriptors};
        texture_cache.SynchronizeDescriptors(false);
    }
    if (!half.stream_uniforms.empty()) {
        buffer_cache.runtime.ResolveDeferredUniforms(
            half.channel_id, half.stream_uniforms, half.entries, uses_descriptor_buffer,
            buffer_cache.DeviceMemory(), buffer_cache.runtime.RenderInlineSpan());
    }
    boost::container::small_vector<u32, 64> local_handles;
    if (half.handles_deferred) {
        Profile::Scope scope{Profile::Zone::ReadHandles};
        const u8* const inline_base = buffer_cache.runtime.RenderInlineBase();
        local_handles.resize(num_image_elements, boost::container::default_init);
        u32* handle_out = local_handles.data();
        const auto read_u32{[&](GPUVAddr addr) -> u32 {
            for (u8 si = 0; si < half.inline_cbuf_count; ++si) {
                const auto& s = half.inline_cbuf_slices[si];
                if (addr >= s.gpu_begin && addr + sizeof(u32) <= s.gpu_begin + s.size) {
                    u32 value;
                    std::memcpy(&value, inline_base + s.ring_offset + (addr - s.gpu_begin),
                                sizeof(value));
                    return value;
                }
            }
            const u32 offset = static_cast<u32>(addr & 0xfff);
            if (offset <= 0xffc) [[likely]] {
                if (const u8* const p = buffer_cache.runtime.LookupRenderGpuPageHost(
                        *gpu_memory, addr & ~GPUVAddr{0xfff})) [[likely]] {
                    u32 value;
                    std::memcpy(&value, p + offset, sizeof(value));
                    return value;
                }
            }
            return gpu_memory->Read<u32>(addr);
        }};
        const auto read_u64{[&](GPUVAddr addr) -> u64 {
            for (u8 si = 0; si < half.inline_cbuf_count; ++si) {
                const auto& s = half.inline_cbuf_slices[si];
                if (addr >= s.gpu_begin && addr + sizeof(u64) <= s.gpu_begin + s.size) {
                    u64 value;
                    std::memcpy(&value, inline_base + s.ring_offset + (addr - s.gpu_begin),
                                sizeof(value));
                    return value;
                }
            }
            const u32 offset = static_cast<u32>(addr & 0xfff);
            if (offset <= 0xff8) [[likely]] {
                if (const u8* const p = buffer_cache.runtime.LookupRenderGpuPageHost(
                        *gpu_memory, addr & ~GPUVAddr{0xfff})) [[likely]] {
                    u64 value;
                    std::memcpy(&value, p + offset, sizeof(value));
                    return value;
                }
            }
            return gpu_memory->Read<u64>(addr);
        }};
        const u64 storage_alignment = device.GetStorageBufferAlignment();
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            const Shader::Info& info{stage_infos[stage]};
            const auto& cbufs{view.state.shader_stages[stage].const_buffers};
            const auto cbuf_address{[&cbufs](u32 cbuf) -> GPUVAddr {
                return cbuf < cbufs.size() && cbufs[cbuf].enabled ? cbufs[cbuf].address
                                                                  : GPUVAddr{};
            }};
            const auto storage_base{[&](u32 binding) -> GPUVAddr {
                if (binding >= info.storage_buffers_descriptors.size()) {
                    return 0;
                }
                const auto& sd = info.storage_buffers_descriptors[binding];
                const GPUVAddr cbuf = cbuf_address(sd.cbuf_index);
                if (cbuf == 0) {
                    return 0;
                }
                GPUVAddr base = read_u64(cbuf + sd.cbuf_offset);
                if (base != 0 && sd.indirect_offset != ~0U) {
                    base = read_u64(base + sd.indirect_offset);
                }
                return base & ~(GPUVAddr{(std::max)(storage_alignment, u64{1})} - 1);
            }};
            const auto read_raw{[&](const auto& desc, u32 index) -> u32 {
                if (desc.handle_program != ~0U) {
                    if (desc.handle_program < info.handle_programs.size()) {
                        return VideoCommon::EvaluateTextureHandleCached(
                            info, desc.handle_program, cbuf_address, read_u32, storage_base,
                            index);
                    }
                    return 0U;
                }
                ASSERT(cbufs[desc.cbuf_index].enabled);
                const GPUVAddr addr{cbufs[desc.cbuf_index].address + desc.cbuf_offset +
                                    (index << desc.size_shift)};
                if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&>) {
                    if (desc.has_secondary) {
                        ASSERT(cbufs[desc.secondary_cbuf_index].enabled);
                        const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +
                                                     desc.secondary_cbuf_offset};
                        return (read_u32(addr) << desc.shift_left) |
                               (read_u32(separate_addr) << desc.secondary_shift_left);
                    }
                }
                return read_u32(addr);
            }};
            u32 ptr_idx = stage_texture_ptr_base[stage];
            for (const auto& desc : info.texture_descriptors) {
                if (desc.count > 1 && desc.handle_program != ~0U) {
                    if (desc.handle_program < info.handle_programs.size()) {
                        VideoCommon::EvaluateTextureHandlesCached(
                            info, desc.handle_program, cbuf_address, read_u32, storage_base,
                            desc.count, [&](u32, u32 raw) { *handle_out++ = raw; });
                    } else {
                        for (u32 index = 0; index < desc.count; ++index) {
                            *handle_out++ = 0U;
                        }
                    }
                    ptr_idx += desc.count;
                    continue;
                }
                if (!any_texture_is_storage_ptr) [[likely]] {
                    for (u32 index = 0; index < desc.count; ++index) {
                        *handle_out++ = read_raw(desc, index);
                    }
                    ptr_idx += desc.count;
                } else {
                    for (u32 index = 0; index < desc.count; ++index) {
                        *handle_out++ = texture_is_storage_ptr[ptr_idx++] != 0
                                            ? 0U
                                            : read_raw(desc, index);
                    }
                }
            }
            for (const auto& desc : info.image_descriptors) {
                for (u32 index = 0; index < desc.count; ++index) {
                    *handle_out++ = read_raw(desc, index);
                }
            }
        }
        ASSERT(handle_out == local_handles.data() + num_image_elements);
    }
    const std::span<const u32> handles_span =
        half.handles_deferred ? std::span<const u32>{local_handles.data(), local_handles.size()}
                              : std::span<const u32>{half.handles.data(), half.handles.size()};
    const auto& regs{view.regs};
    const bool via_header_index{regs.sampler_binding == Maxwell::SamplerBinding::ViaHeaderBinding};
    // EDEN_NX2_PORT_PHASE12: a draw whose handles and image tables match the previous one reuses
    // its descriptor updates instead of resolving every image again.
    const bool storage_images_allowed =
        !VideoCore::PortSwitches::RenderImageFix() || num_image_elements == num_textures;
    const bool can_cache_images = VideoCore::PortSwitches::Phase12() && !unlend_images &&
                                  !separate_set_layout && storage_images_allowed &&
                                  num_image_elements > 0 && num_image_elements <= 32 &&
                                  handles_span.size() <= 32 &&
                                  texture_cache.GetRuntime().OcarinaFsrLodBias() == 0.0f;
    u64 handle_hash{};
    size_t cache_bucket{};
    RenderImageCacheEntry* hit_entry{};
    if (can_cache_images) {
        const size_t handle_count = handles_span.size();
        u64 h = via_header_index ? 0x9E3779B97F4A7C15ULL : 0x517CC1B727220A95ULL;
        const u32* const hdata = handles_span.data();
        for (size_t i = 0; i < handle_count; ++i) {
            h ^= hdata[i] + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
        }
        handle_hash = h;
        cache_bucket = static_cast<size_t>((h ^ (h >> 16)) & (RenderImageCache::Buckets - 1));
        if (render_image_cache) {
            const u64 frame_tick = texture_cache.FrameTick();
            const u64 removal_serial = texture_cache.ImageViewRemovalSerial();
            const u64 scale_epoch = texture_cache.ScaleEpoch();
            const void* const image_table = texture_cache.GraphicsImageTableKey();
            const u64 image_changes = texture_cache.GraphicsImageTableChanges();
            const void* const sampler_table = texture_cache.GraphicsSamplerTableKey();
            const u64 sampler_changes = texture_cache.GraphicsSamplerTableChanges();
            const void* const gpu_mem = texture_cache.GpuMemoryKey();
            for (auto& slot : render_image_cache->buckets[cache_bucket]) {
                if (!slot.valid || slot.hash != handle_hash ||
                    slot.via_header_index != via_header_index ||
                    slot.handles.size() != handle_count || slot.frame_tick != frame_tick ||
                    slot.removal_serial != removal_serial || slot.scale_epoch != scale_epoch ||
                    slot.image_table != image_table || slot.image_changes != image_changes ||
                    slot.sampler_table != sampler_table ||
                    slot.sampler_changes != sampler_changes || slot.gpu_memory != gpu_mem) {
                    continue;
                }
                if (handle_count != 0 &&
                    std::memcmp(slot.handles.data(), hdata, handle_count * sizeof(u32)) != 0) {
                    continue;
                }
                if (!texture_cache.GraphicsImagesMatch(slot.image_snapshot) ||
                    !texture_cache.GraphicsSamplersMatch(slot.sampler_snapshot)) {
                    continue;
                }
                const u64 sampling_serial = texture_cache.SamplingChangeSerial();
                if (slot.sampling_serial != sampling_serial) {
                    if (texture_cache.SampledViewsChange(slot.views)) {
                        continue;
                    }
                    slot.sampling_serial = sampling_serial;
                }
                slot.use_tick = ++render_image_cache->tick;
                render_image_cache->misses = 0;
                hit_entry = &slot;
                break;
            }
        }
    }

    RescalingPushConstant rescaling;
    RenderAreaPushConstant render_area;
    size_t fragment_entry{};
    u64 bound_view_serial{};
    boost::container::small_vector<VideoCommon::ImageViewInOut, 160> views;
    std::span<const VideoCommon::ImageViewInOut> view_span;

    if (hit_entry != nullptr) {
        bound_view_serial = hit_entry->removal_serial;
        {
            Profile::Scope scope{Profile::Zone::DescriptorAcquire};
            guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,
                                           uses_descriptor_buffer);
        }
        const DescriptorUpdateEntry* entries{half.entries.data()};
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            Profile::Scope scope{Profile::Zone::PushDescriptors};
            guest_descriptor_queue.AddEntries({entries, half.stage_entries[stage]});
            entries += half.stage_entries[stage];
            if (stage == 4) {
                fragment_entry = guest_descriptor_queue.UpdateCount();
            }
            const auto [first, count] = hit_entry->stage_ranges[stage];
            if (count != 0) {
                guest_descriptor_queue.AddEntries({hit_entry->entries.data() + first, count});
            }
            const Shader::Info& info{stage_infos[stage]};
            if (info.uses_render_area) {
                render_area.uses_render_area = true;
                const u32 clip_width = regs.surface_clip.width,
                          clip_height = regs.surface_clip.height;
                const bool clip_set = clip_width != 0 && clip_height != 0;
                render_area.words = {
                    static_cast<float>(clip_set ? clip_width : u32{regs.rt[0].width}),
                    static_cast<float>(clip_set ? clip_height : u32{regs.rt[0].height})};
            }
        }
        rescaling.Assign(hit_entry->rescaling);
        buffer_cache.runtime.Arena().PlayCollected(half.commands, half.stamp, half.ensure_vertex_mask);
        view_span = std::span<const VideoCommon::ImageViewInOut>{hit_entry->views.data(),
                                                                 hit_entry->views.size()};
    } else {
        const bool should_capture =
            can_cache_images &&
            (!render_image_cache || render_image_cache->misses < 8 ||
             (render_image_cache->misses & 15) == 0);
        if (can_cache_images && render_image_cache) {
            ++render_image_cache->misses;
        }
        boost::container::small_vector<VideoCommon::SamplerId, 96> samplers;
        boost::container::small_vector<u32, 32> sampler_indices;
        views.reserve(num_image_elements);
        samplers.reserve(num_textures);
        if (should_capture) {
            sampler_indices.reserve(num_textures);
        }
        const u32* handle{handles_span.data()};
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            const Shader::Info& info{stage_infos[stage]};
            u32 last_tsc = ~0U;
            VideoCommon::SamplerId last_sampler{};
            const u8* storage_ptr_flags =
                any_texture_is_storage_ptr
                    ? texture_is_storage_ptr.data() + stage_texture_ptr_base[stage]
                    : nullptr;
            for (const auto& desc : info.texture_descriptors) {
                const bool table = desc.count > 1 && desc.handle_program != ~0U;
                for (u32 index = 0; index < desc.count; ++index, ++handle) {
                    const bool is_ptr =
                        !table && storage_ptr_flags != nullptr && *storage_ptr_flags != 0;
                    if (storage_ptr_flags != nullptr) {
                        ++storage_ptr_flags;
                    }
                    const auto pair{is_ptr ? VideoCommon::NULL_TEXTURE_HANDLE
                                           : TexturePair(*handle, via_header_index)};
                    views.push_back({pair.first});
                    if (should_capture) {
                        sampler_indices.push_back(pair.second);
                    }
                    if (pair.second != last_tsc) {
                        last_tsc = pair.second;
                        last_sampler = texture_cache.GetSamplerId(pair.second, false);
                    }
                    samplers.push_back(last_sampler);
                }
            }
            for (const auto& desc : info.image_descriptors) {
                for (u32 index = 0; index < desc.count; ++index, ++handle) {
                    views.push_back({
                        .index = TexturePair(*handle, via_header_index).first,
                        .blacklist = desc.is_written,
                        .id = {},
                    });
                }
            }
        }
        ASSERT(views.size() == num_image_elements);
        ASSERT(samplers.size() == num_textures);
        {
            Profile::Scope scope{Profile::Zone::FillImageViews};
            texture_cache.FillImageViews(std::span(views.data(), views.size()), false,
                                         unlend_images);
        }
        bound_view_serial = texture_cache.ImageViewRemovalSerial();
        {
            Profile::Scope scope{Profile::Zone::DescriptorAcquire};
            guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,
                                           uses_descriptor_buffer);
        }
        const VideoCommon::SamplerId* samplers_it{samplers.data()};
        const VideoCommon::ImageViewInOut* views_it{views.data()};
        const DescriptorUpdateEntry* entries{half.entries.data()};
        SeparateArrayRefs render_separate_refs{.arrays = {}, .draw = NextSeparateDraw()};
        boost::container::small_vector<DescriptorUpdateEntry, 32> captured_entries;
        std::array<std::pair<u16, u16>, NUM_STAGES> captured_ranges{};
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!stages_present[stage]) {
                continue;
            }
            Profile::Scope scope{Profile::Zone::PushDescriptors};
            guest_descriptor_queue.AddEntries({entries, half.stage_entries[stage]});
            entries += half.stage_entries[stage];
            const size_t img_first = guest_descriptor_queue.UpdateCount();
            if (stage == 4) {
                fragment_entry = img_first;
            }
            const Shader::Info& info{stage_infos[stage]};
            PushImageDescriptors(texture_cache, guest_descriptor_queue, info, rescaling,
                                 samplers_it, views_it,
                                 stage_separates[stage] ? &render_separate_refs : nullptr);
            if (should_capture) {
                const size_t img_end = guest_descriptor_queue.UpdateCount();
                const size_t img_count = img_end - img_first;
                captured_ranges[stage] = {static_cast<u16>(captured_entries.size()),
                                          static_cast<u16>(img_count)};
                if (img_count != 0) {
                    const DescriptorUpdateEntry* const data = guest_descriptor_queue.UpdateData();
                    captured_entries.insert(captured_entries.end(), data + img_first,
                                            data + img_end);
                }
            }
            if (info.uses_render_area) {
                render_area.uses_render_area = true;
                const u32 clip_width = regs.surface_clip.width,
                          clip_height = regs.surface_clip.height;
                const bool clip_set = clip_width != 0 && clip_height != 0;
                render_area.words = {
                    static_cast<float>(clip_set ? clip_width : u32{regs.rt[0].width}),
                    static_cast<float>(clip_set ? clip_height : u32{regs.rt[0].height})};
            }
        }
        if (should_capture && bound_view_serial == texture_cache.ImageViewRemovalSerial() &&
            !texture_cache.SampledViewsChange(views)) {
            if (!render_image_cache) {
                render_image_cache = std::make_unique<RenderImageCache>();
                render_image_cache->misses = 1;
            }
            auto& bucket = render_image_cache->buckets[cache_bucket];
            RenderImageCacheEntry* target =
                (!bucket[0].valid || (bucket[1].valid && bucket[0].use_tick <= bucket[1].use_tick))
                    ? &bucket[0]
                    : &bucket[1];
            target->valid = false;
            if (texture_cache.CaptureGraphicsImages(views, target->image_snapshot)) {
                texture_cache.CaptureGraphicsSamplers(sampler_indices, samplers,
                                                      target->sampler_snapshot);
                if (target->sampler_snapshot.valid) {
                    target->hash = handle_hash;
                    target->handles.assign(handles_span.begin(), handles_span.end());
                    target->via_header_index = via_header_index;
                    target->frame_tick = texture_cache.FrameTick();
                    target->removal_serial = bound_view_serial;
                    target->scale_epoch = texture_cache.ScaleEpoch();
                    target->sampling_serial = texture_cache.SamplingChangeSerial();
                    target->image_table = texture_cache.GraphicsImageTableKey();
                    target->image_changes = texture_cache.GraphicsImageTableChanges();
                    target->sampler_table = texture_cache.GraphicsSamplerTableKey();
                    target->sampler_changes = texture_cache.GraphicsSamplerTableChanges();
                    target->gpu_memory = texture_cache.GpuMemoryKey();
                    target->views.assign(views.begin(), views.end());
                    target->entries.assign(captured_entries.begin(), captured_entries.end());
                    target->stage_ranges = captured_ranges;
                    target->rescaling = rescaling.Data();
                    target->use_tick = ++render_image_cache->tick;
                    target->valid = true;
                }
            }
        }
        buffer_cache.runtime.Arena().PlayCollected(half.commands, half.stamp, half.ensure_vertex_mask);
        if (!BindSeparateSet(render_separate_refs)) {
            return false;
        }
        view_span = std::span<const VideoCommon::ImageViewInOut>{views.data(), views.size()};
    }
    bool mesh_reads_target{};
    {
        Profile::Scope scope{Profile::Zone::RenderTargets};
        texture_cache.UpdateRenderTargets(false);
        mesh_reads_target = HoistsMeshDispatches() && scheduler.HasHoistSlot() &&
                            texture_cache.SamplesRenderTarget(view_span);
        texture_cache.CheckFeedbackLoop(view_span, bound_view_serial);
        const bool views_retired = bound_view_serial != texture_cache.ImageViewRemovalSerial();
        if (!CheckColorFeedbackLoop(view_span, stages_present, fragment_entry, views_retired)) {
            return false;
        }
        if (scheduler.HasFragmentBarrier() &&
            (scheduler.RenderPassHasStores() || views_retired ||
             texture_cache.SamplesRenderTarget(view_span))) {
            scheduler.RequestOutsideRenderPassOperationContext();
        }
    }
    if (IsBuilt() && (!pipeline || build->Failed())) {
        return false;
    }
    Profile::Scope scope{Profile::Zone::ConfigureDraw};
    return ConfigureDraw(rescaling, render_area, nullptr, mesh_reads_target);
}

bool GraphicsPipeline::BindSeparateSet(const SeparateArrayRefs& refs) {
    current_separate_set.reset();
    if (!separate_set_layout) {
        return true;
    }
    current_separate_set =
        GetSeparateSetCache(*separate_pool)
            .Get(device, scheduler, separate_set_layout,
                 std::span(separate_arrays.data(), separate_arrays.size()), refs);
    return current_separate_set != nullptr;
}

u64 KeptGraphicsStages::Bytes() const noexcept {
    u64 bytes = sizeof(*this);
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        bytes += spirv[stage].size() + (infos[stage] ? sizeof(Shader::Info) : 0);
    }
    if (mesh_emulation) {
        bytes += (mesh_emulation->vertex_spirv.size() + mesh_emulation->distribution_spirv.size()) *
                 sizeof(u32);
    }
    return bytes;
}

KeptGraphicsStages GraphicsPipeline::TakeKeptStages() {
    KeptGraphicsStages kept{
        .spirv = std::move(kept_spirv),
        .mesh_emulation = mesh_emulation,
        .mapped_pointers = mapped_pointers,
    };
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (!kept.spirv[stage].empty()) {
            kept.infos[stage] = std::make_unique<Shader::Info>(stage_infos[stage]);
        }
    }
    return kept;
}

void GraphicsPipeline::AddTransition(GraphicsPipeline* transition) {
    transition_hashes.push_back(QuickKeyHash(transition->key));
    transition_keys.push_back(transition->key);
    transitions.push_back(transition);
}

VideoCommon::SameState::ConfigureState GraphicsPipeline::CurrentConfigureState(bool is_indexed) {
    using namespace VideoCommon::SameState;
    ConfigureState state{};
    const auto& regs{maxwell3d->regs};
    state.pipeline = this;
    state.scheduler = &scheduler;
    state.engine = maxwell3d;
    state.memory = gpu_memory;
    state.is_indexed = is_indexed;
    state.render_pass_active = scheduler.IsRenderPassActive();
    state.pipeline_bound = scheduler.BoundGraphicsPipeline() == this;
    state.built = IsBuilt();
    state.rescaling = texture_cache.IsRescaling();
    state.sampled_target = configure_sampled_target;
    state.has_fragment_barrier = scheduler.HasFragmentBarrier();
    state.render_pass_has_stores = scheduler.RenderPassHasStores();
    state.memory_changed =
        VideoCommon::Nx2FastDraw::g_memory_changed.load(std::memory_order_relaxed);
    state.changes_landing =
        VideoCommon::Nx2FastDraw::g_changes_landing.load(std::memory_order_acquire);
    state.tick = scheduler.CurrentTick();
    state.render_targets_serial = texture_cache.RenderTargetsSerial();
    state.fast_draw_serial = VideoCommon::Nx2FastDraw::g_serial.load(std::memory_order_relaxed);
    state.sync_serial = VideoCommon::Nx2FastDraw::g_sync_serial.load(std::memory_order_relaxed);
    state.map_serial = gpu_memory->MapSerial();
    state.host_pointer_serial = gpu_memory->HostPointerSerial();
    state.sampling_serial = texture_cache.SamplingChangeSerial();
    state.image_table_changes = texture_cache.GraphicsImageTableChanges();
    state.sampler_table_changes = texture_cache.GraphicsSamplerTableChanges();
    state.image_removal_serial = texture_cache.ImageViewRemovalSerial();
    state.scale_epoch = texture_cache.ScaleEpoch();
    state.vertex_bindings = buffer_cache.KeptGraphicsBindingsHash(true, false, false);
    state.storage_bindings = buffer_cache.KeptGraphicsBindingsHash(false, true, false);
    state.texture_bindings = buffer_cache.KeptGraphicsBindingsHash(false, false, true);
    state.uniform_bindings = buffer_cache.KeptGraphicsUniformsHash();
    state.buffer_cpu_dirty_serial = buffer_cache.ExternalCpuDirtySerial();
    state.buffer_tracked_write_serial = buffer_cache.TrackedWriteSerial();
    state.buffer_gpu_dirty_serial = buffer_cache.GpuDirtySerial();
    const DescriptorUpdateEntry* const payload = guest_descriptor_queue.UpdateData();
    const size_t entries = guest_descriptor_queue.UpdateCount();
    u64 payload_hash = 0xcbf29ce484222325ULL;
    if (payload != nullptr) {
        for (size_t entry = 0; entry < entries; ++entry) {
            const auto* const bytes = reinterpret_cast<const u8*>(payload + entry);
            for (size_t byte = 0; byte < sizeof(DescriptorUpdateEntry); ++byte) {
                payload_hash = (payload_hash ^ bytes[byte]) * 0x100000001b3ULL;
            }
        }
    }
    state.descriptor_payload_hash = payload_hash;
    state.descriptor_payload_entries = entries;
    state.descriptor_payload_address = payload;
    state.descriptor_generation = descriptor_buffer_ring.CurrentGeneration();
    state.descriptor_buffer_bound = scheduler.DescriptorBufferBound();
    state.descriptor_buffer_chunk = scheduler.DescriptorBufferChunk();
    state.separate_set = current_separate_set.get();
    state.rescale_up_factor = Settings::values.resolution_info.up_factor;
    state.rescale_down_factor = Settings::values.resolution_info.down_factor;
    state.clip_x = static_cast<u32>(regs.surface_clip.x);
    state.clip_y = static_cast<u32>(regs.surface_clip.y);
    state.clip_width = static_cast<u32>(regs.surface_clip.width);
    state.clip_height = static_cast<u32>(regs.surface_clip.height);
    state.rt0_width = static_cast<u32>(regs.rt[0].width);
    state.rt0_height = static_cast<u32>(regs.rt[0].height);
    state.dirty_flags = 0;
    for (size_t bit = 0; bit < 64; ++bit) {
        if (bit >= VideoCommon::Dirty::LastCommonEntry ||
            bit == VideoCommon::Dirty::RescaleViewports ||
            bit == VideoCommon::Dirty::RescaleScissors ||
            bit == VideoCommon::Dirty::DepthBiasGlobal) {
            continue;
        }
        if (maxwell3d->dirty.flags[bit]) {
            state.dirty_flags |= u64{1} << bit;
        }
    }
    state.image_table = texture_cache.GraphicsImageTableKey();
    state.sampler_table = texture_cache.GraphicsSamplerTableKey();
    state.tex_header_address = regs.tex_header.Address();
    state.tex_sampler_address = regs.tex_sampler.Address();
    state.tex_header_limit = regs.tex_header.limit;
    state.tex_sampler_limit = regs.tex_sampler.limit;
    state.via_header_index = regs.sampler_binding == Maxwell::SamplerBinding::ViaHeaderBinding;
    state.fsr_lod_bias = texture_cache.GetRuntime().OcarinaFsrLodBias();
    state.texture_frame_tick = texture_cache.FrameTick();
    state.draw_indirect_active = buffer_cache.DrawIndirectActive();
    const auto& draw = maxwell3d->draw_manager.draw_state;
    state.inline_index = !draw.inline_index_draw_indexes.empty();
    state.vertex_repacked = buffer_cache.runtime.AnyVertexRepacked();
    state.enabled_vertex_buffers = buffer_cache.EnabledVertexBuffersMask();
    state.topology = static_cast<u32>(draw.topology);
    state.draw_mode = static_cast<u32>(draw.draw_mode);
    state.draw_indexed = draw.draw_indexed;
    state.draw_element_count = draw.draw_element_count;
    state.base_index = draw.base_index;
    state.base_instance = draw.base_instance;
    state.instance_count = draw.instance_count;
    state.drawn_instances = draw.drawn_instances;
    state.vertex_buffer_first = draw.vertex_buffer.first;
    state.vertex_buffer_count = draw.vertex_buffer.count;
    state.index_buffer_start = draw.index_buffer.StartAddress();
    state.index_buffer_end = draw.index_buffer.EndAddress();
    state.index_format = static_cast<u32>(draw.index_buffer.format);
    state.index_buffer_first = draw.index_buffer.first;
    state.index_buffer_count = draw.index_buffer.count;
    state.buffer_frame_tick = buffer_cache.FrameTick();
    state.buffer_deletions = buffer_cache.BufferDeletions();
    state.vertex_buffers_serial = buffer_cache.VertexBuffersSerial();
    state.buffer_channel = buffer_cache.CurrentChannel();
    u64 vertex_streams = 0xcbf29ce484222325ULL;
    for (size_t index = 0; index < Maxwell::NumVertexArrays; ++index) {
        const auto& stream = regs.vertex_streams[index];
        const u64 words[] = {u64{stream.enable.Value()}, u64{stream.stride.Value()},
                             u64{stream.address_high}, u64{stream.address_low}, u64{stream.frequency}};
        for (const u64 word : words) {
            vertex_streams = (vertex_streams ^ word) * 0x100000001b3ULL;
        }
    }
    state.vertex_streams_hash = vertex_streams;
    u64 const_buffers = 0xcbf29ce484222325ULL;
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        const auto& stage_state = maxwell3d->state.shader_stages[stage];
        for (size_t slot = 0; slot < stage_state.const_buffers.size(); ++slot) {
            const auto& buffer = stage_state.const_buffers[slot];
            const auto mix = [&const_buffers](u64 value) {
                const_buffers = (const_buffers ^ value) * 0x100000001b3ULL;
            };
            mix(buffer.enabled ? 1ULL : 0ULL);
            mix(buffer.address);
            mix(buffer.size);
            mix(stage_state.const_buffer_bind_tokens[slot]);
        }
    }
    state.const_buffers_hash = const_buffers;
    return state;
}

template <typename Spec>
bool GraphicsPipeline::ConfigureImpl(bool is_indexed, std::optional<PreparedBinding>* deferred) {
    VideoCommon::DrainStats::CostTimer drain_cost{VideoCommon::DrainStats::CostKind::Configure};
    const bool same_configure = VideoCommon::SameState::SameConfigure();
    if (VideoCommon::SameState::ConfigureGateApplies(
            same_configure, deferred != nullptr, VideoCommon::GpuSplit::CanReuseDrawState()) &&
        VideoCommon::Nx2FastDraw::Enabled() && !RecordingSampledTextures() &&
        !DrawReuseProbeEnabled() && !VideoCommon::DrawStateStats::Enabled() &&
        !TextureMemoVerify() && !DeltaDescriptorsVerify() && !verify_delta && IsBuilt() &&
        !Failed() && !mesh_emulation.has_value() && !IsMeshPipeline() && !IsEmulatedMesh() &&
        !writes_storage && !writes_images && !configure_sampled_target &&
        maxwell3d->regs.transform_feedback_enabled == 0 &&
        texture_cache.GetRuntime().OcarinaFsrLodBias() == 0.0f &&
        !texture_cache.HasA2B10G10R10ColorRT() && !buffer_cache.any_buffer_uploaded &&
        !VideoCommon::Nx2FastDraw::g_memory_changed.load(std::memory_order_relaxed) &&
        VideoCommon::Nx2FastDraw::g_changes_landing.load(std::memory_order_acquire) == 0 &&
        scheduler.IsRenderPassActive() && scheduler.BoundGraphicsPipeline() == this &&
        !scheduler.HasFragmentBarrier() && !scheduler.RenderPassHasStores() &&
        delta_blocker == DeltaBlocker::None && delta_views_valid && !DeltaImagesChange() &&
        !ComputedHandlesChanged() &&
        !buffer_cache.DrawIndirectActive() && !buffer_cache.runtime.AnyVertexRepacked() &&
        maxwell3d->draw_manager.draw_state.inline_index_draw_indexes.empty() &&
        configure_gate.Valid()) {
        const auto state = CurrentConfigureState(is_indexed);
        if (configure_gate.Matches(state, scheduler.RecordingEpoch(),
                                   scheduler.RenderPassSerial())) {
            if (current_separate_set) {
                current_separate_set->Use(scheduler.CurrentTick());
            }
            capture_delta = false;
            drain_cost.Skip();
            return true;
        }
    }
    if (same_configure) {
        configure_gate.Reset();
    }
    long long since = ::Eden::Performance::MarkStart();
    boost::container::small_vector<VideoCommon::ImageViewInOut, 160> views;
    // Large handle arrays read from the handle cache: where their views start and a key that is
    // the same exactly when their texture header indices are (TextureCache::ReuseImageViewRange).
    boost::container::small_vector<std::pair<u32, u64>, 8> array_keys;
    boost::container::small_vector<VideoCommon::SamplerId, 96> samplers;
    views.reserve(num_image_elements);
    samplers.reserve(num_textures);
    const bool captured_delta =
        std::exchange(capture_delta, false) && delta_blocker == DeltaBlocker::None;
    if (captured_delta) {
        delta_computed_handles.clear();
        delta_computed_values.clear();
    }

    namespace Profile = VideoCommon::Nx2Profile;
    {
        Profile::Scope scope{Profile::Zone::SyncDescriptors};
        texture_cache.SynchronizeDescriptors(false);
    }

    buffer_cache.SetUniformBuffersState(enabled_uniform_buffer_masks, &uniform_buffer_sizes);

    const auto& regs{maxwell3d->regs};
    const bool via_header_index{regs.sampler_binding == Maxwell::SamplerBinding::ViaHeaderBinding};

    const bool use_memo{texture_memo_eligible && !RecordingSampledTextures()};
    const bool verify_memo{use_memo && TextureMemoVerify()};
    boost::container::small_vector<GPUVAddr, 32> handle_addresses;
    boost::container::small_vector<VideoCommon::TextureHandleRead, 32> handle_reads;
    boost::container::small_vector<VideoCommon::ImageViewInOut, 32> memo_views;
    boost::container::small_vector<VideoCommon::SamplerId, 32> memo_samplers;
    std::vector<VideoCommon::ImageId> memo_prepared;
    std::vector<VideoCommon::ImageId> full_prepared;
    bool memo_hit{};
    if (use_memo) {
        const auto collect_addresses{[&](size_t stage) LAMBDA_FORCEINLINE {
            const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};
            for (const auto& desc : stage_infos[stage].texture_descriptors) {
                ASSERT(cbufs[desc.cbuf_index].enabled);
                for (u32 index = 0; index < desc.count; ++index) {
                    handle_addresses.push_back(cbufs[desc.cbuf_index].address + desc.cbuf_offset +
                                               (index << desc.size_shift));
                }
            }
        }};
        if constexpr (Spec::enabled_stages[0]) {
            collect_addresses(0);
        }
        if constexpr (Spec::enabled_stages[1]) {
            collect_addresses(1);
        }
        if constexpr (Spec::enabled_stages[2]) {
            collect_addresses(2);
        }
        if constexpr (Spec::enabled_stages[3]) {
            collect_addresses(3);
        }
        if constexpr (Spec::enabled_stages[4]) {
            collect_addresses(4);
        }
        views.resize(num_image_elements);
        samplers.resize(num_textures);
        if (verify_memo) {
            // The full resolve prepares the images: the memo only lists those it would prepare.
            texture_cache.LogPrepares(&memo_prepared, true);
        }
        memo_hit = texture_cache.ResolveMemoizedTextures(
            texture_memo, std::span(handle_addresses.data(), handle_addresses.size()),
            std::span(views.data(), views.size()), std::span(samplers.data(), samplers.size()));
        if (verify_memo) {
            texture_cache.LogPrepares(nullptr, false);
        }
        if (memo_hit && verify_memo) {
            memo_views.assign(views.begin(), views.end());
            memo_samplers.assign(samplers.begin(), samplers.end());
        }
        if (!memo_hit || verify_memo) {
            views.clear();
            samplers.clear();
        }
    }
    const bool resolve_in_full{!memo_hit || verify_memo};

    const auto config_stage{[&](size_t stage) LAMBDA_FORCEINLINE {
        const Shader::Info& info{stage_infos[stage]};
        buffer_cache.UnbindGraphicsStorageBuffers(stage);
        if constexpr (Spec::has_storage_buffers) {
            size_t ssbo_index{};
            for (const auto& desc : info.storage_buffers_descriptors) {
                ASSERT(desc.count == 1);
                buffer_cache.BindGraphicsStorageBuffer(stage, ssbo_index, desc.cbuf_index,
                                                       desc.cbuf_offset, desc.is_written,
                                                       desc.indirect_offset);
                ++ssbo_index;
            }
        }
        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};
        const auto cbuf_address{[&cbufs](u32 cbuf) -> GPUVAddr {
            return cbuf < cbufs.size() && cbufs[cbuf].enabled ? cbufs[cbuf].address : GPUVAddr{};
        }};
        // Records each handle computed at draw time (ComputedHandlesChanged evaluates them again):
        // one entry per descriptor, and its elements' values in order.
        const auto note_computed{[&](const auto& desc, u32 element, u32 value) {
            if (!captured_delta) {
                return;
            }
            using Desc = std::remove_cvref_t<decltype(desc)>;
            const auto [kind, first] = [&]() -> std::pair<ComputedHandleKind, const Desc*> {
                if constexpr (std::is_same_v<Desc, Shader::TextureBufferDescriptor>) {
                    return {TextureBuffer, info.texture_buffer_descriptors.data()};
                } else if constexpr (std::is_same_v<Desc, Shader::ImageBufferDescriptor>) {
                    return {ImageBuffer, info.image_buffer_descriptors.data()};
                } else if constexpr (std::is_same_v<Desc, Shader::TextureDescriptor>) {
                    return {Texture, info.texture_descriptors.data()};
                } else {
                    return {Image, info.image_descriptors.data()};
                }
            }();
            if (element == 0) {
                delta_computed_handles.push_back({static_cast<u8>(stage), kind,
                                                  static_cast<u16>(&desc - first), 0,
                                                  static_cast<u32>(delta_computed_values.size())});
            }
            ++delta_computed_handles.back().count;
            delta_computed_values.push_back(value);
        }};
        u64 last_handle_page{~u64{0}};
        const u8* last_handle_page_ptr{};
        const auto read_u32{[&](GPUVAddr addr) -> u32 {
            // EDEN_NX2_RENDER_PAYLOAD_GUARD=1: a posted payload write may cover this word. The
            // page-pointer cache below cannot see it, so read through the guard that waits for
            // the payload, as the base Read<u32> does. HasPendingPayload() is false when off.
            if (VideoCommon::GpuSplit::Get().HasPendingPayload()) [[unlikely]] {
                return gpu_memory->Read<u32>(addr);
            }
            const u32 off = static_cast<u32>(addr & 0xFFFu);
            if (off <= 0xFFCu) {
                const u64 page = addr >> 12;
                if (page != last_handle_page) {
                    last_handle_page = page;
                    last_handle_page_ptr = gpu_memory->GetPointer(page << 12);
                }
                if (last_handle_page_ptr != nullptr) {
                    u32 val{};
                    std::memcpy(&val, last_handle_page_ptr + off, sizeof(val));
                    return val;
                }
            }
            return gpu_memory->Read<u32>(addr);
        }};
        const auto read_handle{[&](const auto& desc, u32 index) {
            if (desc.handle_program != ~0U) {
                // Read by the shader from a storage buffer: computed for this draw.
                const u32 value{VideoCommon::EvaluateTextureHandle(
                    info, desc.handle_program, *gpu_memory, cbuf_address,
                    device.GetStorageBufferAlignment(), index)};
                note_computed(desc, index, value);
                return TexturePair(value, via_header_index);
            }
            ASSERT(cbufs[desc.cbuf_index].enabled);
            const u32 index_offset{index << desc.size_shift};
            const u32 offset{desc.cbuf_offset + index_offset};
            const GPUVAddr addr{cbufs[desc.cbuf_index].address + offset};
            if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||
                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {
                if (desc.has_secondary) {
                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);
                    const u32 second_offset{desc.secondary_cbuf_offset};
                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +
                                                 second_offset};
                    const u32 lhs_raw{read_u32(addr) << desc.shift_left};
                    const u32 rhs_raw{read_u32(separate_addr) << desc.secondary_shift_left};
                    const u32 raw{lhs_raw | rhs_raw};
                    return TexturePair(raw, via_header_index);
                }
            }
            return TexturePair(read_u32(addr), via_header_index);
        }};
        // A large array of handles read from a constant buffer: resolved from the per-thread
        // cache while its bytes, sampler word and sampler table are unchanged (HandleArrayEntry).
        const auto cached_handle_array{[&](const Shader::TextureDescriptor& desc) -> bool {
            if (desc.count < HANDLE_ARRAY_MIN_COUNT || desc.handle_program != ~0U ||
                desc.handle_is_pointer_word || !cbufs[desc.cbuf_index].enabled ||
                (desc.has_secondary && !cbufs[desc.secondary_cbuf_index].enabled)) {
                return false;
            }
            const u64 bytes = u64{desc.count} << desc.size_shift;
            const GPUVAddr base = cbufs[desc.cbuf_index].address + desc.cbuf_offset;
            if (gpu_memory->OverlapsSyncpointShim(base, bytes)) {
                return false;
            }
            if (!desc.has_secondary) {
                // HandleIsStoragePointer: an element that is a storage buffer's pointer word.
                const u64 first = desc.cbuf_offset;
                for (const auto& storage : info.storage_buffers_descriptors) {
                    if (storage.cbuf_index == desc.cbuf_index && storage.cbuf_offset + 8 > first &&
                        storage.cbuf_offset < first + bytes) {
                        return false;
                    }
                }
            }
            static thread_local std::unordered_map<HandleArrayKey, HandleArrayEntry,
                                                   HandleArrayKeyHash>
                cache;
            static thread_local std::vector<u8> scratch;
            const HandleArrayKey array_key{
                .base = base,
                .count = desc.count,
                .size_shift = desc.size_shift,
                .shift_left = desc.has_secondary ? desc.shift_left : 0,
                .secondary_shift_left = desc.has_secondary ? desc.secondary_shift_left : 0,
                .has_secondary = desc.has_secondary,
            };
            const u32 secondary =
                desc.has_secondary
                    ? gpu_memory->Read<u32>(cbufs[desc.secondary_cbuf_index].address +
                                            desc.secondary_cbuf_offset)
                    : 0;
            // Compared where the guest keeps it when the range is one host mapping.
            const u8* data = gpu_memory->GetSpan(array_key.base, bytes);
            if (data == nullptr) {
                scratch.resize(bytes);
                gpu_memory->ReadBlockUnsafe(array_key.base, scratch.data(), bytes);
                data = scratch.data();
            }
            if (cache.size() > 512) {
                cache.clear();
            }
            HandleArrayEntry& entry = cache[array_key];
            if (entry.valid && entry.memory == gpu_memory &&
                entry.sampler_table == texture_cache.GraphicsSamplerTableKey() &&
                entry.sampler_changes == texture_cache.GraphicsSamplerTableChanges() &&
                entry.secondary == secondary && entry.via_header_index == via_header_index &&
                entry.raw.size() == bytes && std::memcmp(entry.raw.data(), data, bytes) == 0 &&
                texture_cache.GraphicsSamplersMatch(entry.sampler_descriptors)) {
                g_handle_array_hits.fetch_add(1, std::memory_order_relaxed);
                array_keys.push_back({static_cast<u32>(views.size()), entry.serial << 1});
                views.insert(views.end(), entry.views.begin(), entry.views.end());
                samplers.insert(samplers.end(), entry.samplers.begin(), entry.samplers.end());
                return true;
            }
            g_handle_array_misses.fetch_add(1, std::memory_order_relaxed);
            entry.valid = false;
            entry.raw.assign(data, data + bytes);
            static thread_local std::vector<u32> sampler_indices;
            sampler_indices.resize(desc.count);
            entry.samplers.resize(desc.count);
            for (u32 index = 0; index < desc.count; ++index) {
                u32 word;
                std::memcpy(&word, entry.raw.data() + (size_t{index} << desc.size_shift),
                            sizeof(word));
                const u32 raw = desc.has_secondary
                                    ? (word << desc.shift_left) |
                                          (secondary << desc.secondary_shift_left)
                                    : word;
                const auto handle{TexturePair(raw, via_header_index)};
                sampler_indices[index] = handle.second;
                entry.samplers[index] = texture_cache.GetSamplerId(handle.second, false);
                views.push_back({handle.first});
            }
            texture_cache.CaptureGraphicsSamplers(sampler_indices, entry.samplers,
                                                  entry.sampler_descriptors);
            entry.views.assign(views.end() - desc.count, views.end());
            entry.serial = g_handle_array_serial.fetch_add(1, std::memory_order_relaxed) + 1;
            array_keys.push_back({static_cast<u32>(views.size() - desc.count), entry.serial << 1});
            samplers.insert(samplers.end(), entry.samplers.begin(), entry.samplers.end());
            entry.memory = gpu_memory;
            entry.sampler_table = texture_cache.GraphicsSamplerTableKey();
            entry.sampler_changes = texture_cache.GraphicsSamplerTableChanges();
            entry.secondary = secondary;
            entry.via_header_index = via_header_index;
            entry.valid = true;
            return true;
        }};
        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {
            for (u32 index = 0; index < desc.count; ++index) {
                const auto handle{read_handle(desc, index)};
                views.push_back({
                    .index = handle.first,
                    .blacklist = blacklist,
                    .id = {}
                });
            }
        }};
        if constexpr (Spec::has_texture_buffers) {
            for (const auto& desc : info.texture_buffer_descriptors) {
                add_image(desc, false);
            }
        }
        if constexpr (Spec::has_image_buffers) {
            for (const auto& desc : info.image_buffer_descriptors) {
                add_image(desc, false);
            }
        }
        if (resolve_in_full) {
            u32 texture{};
            u32 ptr_elem{stage_texture_ptr_base[stage]};
            u32 last_sampler_index{~0U};
            VideoCommon::SamplerId last_sampler{};
            for (const auto& desc : info.texture_descriptors) {
                if (desc.count > 1 && desc.handle_program != ~0U) {
                    // A table of handles the shader indexes (one shadow map per light, say), read
                    // in one go; elements repeating a sampler share its lookup. A pipeline with
                    // handle programs never takes the texture memo (texture_memo_eligible).
                    const size_t first{views.size()};
                    VideoCommon::EvaluateTextureHandles(
                        info, desc.handle_program, *gpu_memory, cbuf_address,
                        device.GetStorageBufferAlignment(), desc.count, [&](u32 element, u32 raw) {
                            note_computed(desc, element, raw);
                            const auto handle{TexturePair(raw, via_header_index)};
                            views.push_back({handle.first});
                            if (handle.second != last_sampler_index) {
                                last_sampler = texture_cache.GetSamplerId(handle.second, false);
                                last_sampler_index = handle.second;
                            }
                            samplers.push_back(last_sampler);
                        });
                    ptr_elem += desc.count;
                    if (VideoCommon::HandleTableNotes::Wanted()) {
                        std::vector<u32> tics(desc.count);
                        for (u32 index = 0; index < desc.count; ++index) {
                            tics[index] = views[first + index].index;
                        }
                        VideoCommon::HandleTableNotes::Note(key.unique_hashes[stage + 1], texture,
                                                            tics);
                    }
                    ++texture;
                    continue;
                }
                if (!use_memo && cached_handle_array(desc)) {
                    ptr_elem += desc.count;
                    ++texture;
                    continue;
                }
                for (u32 index = 0; index < desc.count; ++index, ++ptr_elem) {
                    const auto handle{
                        (any_texture_is_storage_ptr && texture_is_storage_ptr[ptr_elem] != 0)
                            ? VideoCommon::NULL_TEXTURE_HANDLE
                            : read_handle(desc, index)};
                    views.push_back({handle.first});

                    if (handle.second != last_sampler_index) {
                        last_sampler = texture_cache.GetSamplerId(handle.second, false);
                        last_sampler_index = handle.second;
                    }
                    samplers.push_back(last_sampler);
                    if (use_memo) {
                        handle_reads.push_back(
                            {handle_addresses[handle_reads.size()],
                             via_header_index ? handle.first : handle.first | (handle.second << 20)});
                    }
                }
                ++texture;
            }
        }
        if constexpr (Spec::has_images) {
            for (const auto& desc : info.image_descriptors) {
                add_image(desc, desc.is_written);
            }
        }

        return true;
    }};
    {
        Profile::Scope scope{Profile::Zone::ReadHandles};
        if constexpr (Spec::enabled_stages[0]) {
            config_stage(0);
        }
        if constexpr (Spec::enabled_stages[1]) {
            config_stage(1);
        }
        if constexpr (Spec::enabled_stages[2]) {
            config_stage(2);
        }
        if constexpr (Spec::enabled_stages[3]) {
            config_stage(3);
        }
        if constexpr (Spec::enabled_stages[4]) {
            config_stage(4);
        }
    }
    ASSERT(views.size() == num_image_elements);
    ASSERT(samplers.size() == num_textures);
    if (Profile::Enabled()) {
        static thread_local u64 report_start{};
        const u64 now = Profile::Now();
        if (report_start == 0) {
            report_start = now;
        } else if (now - report_start > 10'000'000'000ULL) {
            LOG_INFO(Render_Vulkan,
                     "Texture arrays in 10 s: handles kept {} / read {}, views kept {} / "
                     "resolved {}",
                     g_handle_array_hits.exchange(0), g_handle_array_misses.exchange(0),
                     g_view_range_hits.exchange(0), g_view_range_misses.exchange(0));
            report_start = now;
        }
    }
    // Texture arrays of 64 or more elements (Kirby Air Riders binds four 1,024-element tables
    // to each draw) take the views resolved for the same indices earlier in the frame
    // (TextureCache::ReuseImageViewRange); the rest is resolved as usual.
    boost::container::small_vector<std::pair<u32, u32>, 8> array_ranges;
    boost::container::small_vector<bool, 8> range_in_set1;
    boost::container::small_vector<u64, 8> range_fill;
    size_t fragment_range_start{};
    if (resolve_in_full && !use_memo) {
        u32 offset{};
        for (size_t stage = 0; stage < Spec::enabled_stages.size(); ++stage) {
            if (!Spec::enabled_stages[stage]) {
                continue;
            }
            if (stage == 4) {
                fragment_range_start = array_ranges.size();
            }
            const Shader::Info& stage_info{stage_infos[stage]};
            offset += Shader::NumDescriptors(stage_info.texture_buffer_descriptors);
            offset += Shader::NumDescriptors(stage_info.image_buffer_descriptors);
            for (const auto& desc : stage_info.texture_descriptors) {
                if (desc.count >= HANDLE_ARRAY_MIN_COUNT) {
                    array_ranges.emplace_back(offset, desc.count);
                    range_in_set1.push_back(stage_separates[stage] && separate_set_layout &&
                                            Shader::IsSeparateTextureArray(desc));
                }
                offset += desc.count;
            }
            offset += Shader::NumDescriptors(stage_info.image_descriptors);
        }
        ASSERT(offset == views.size());
    }
    // The distinct views of each range, for the checks that only ask which images are sampled.
    boost::container::small_vector<const std::vector<VideoCommon::ImageViewInOut>*, 8>
        range_distinct;
    const auto key_at = [&](u32 first) -> u64 {
        for (const auto& [offset, range_key] : array_keys) {
            if (offset == first) {
                return range_key;
            }
        }
        return 0;
    };
    const auto fill_with_kept_arrays = [&] {
        const std::span<VideoCommon::ImageViewInOut> all{views.data(), views.size()};
        const u64 removal_before = texture_cache.ImageViewRemovalSerial();
        boost::container::small_vector<bool, 8> reused(array_ranges.size());
        range_distinct.assign(array_ranges.size(), nullptr);
        range_fill.assign(array_ranges.size(), 0);
        u32 cursor{};
        for (size_t i = 0; i < array_ranges.size(); ++i) {
            const auto [first, count] = array_ranges[i];
            range_distinct[i] = texture_cache.ReuseImageViewRange(all.subspan(first, count),
                                                                  key_at(first), &range_fill[i]);
            if (range_distinct[i] == nullptr) {
                continue;
            }
            reused[i] = true;
            if (cursor < first) {
                texture_cache.FillImageViews(all.subspan(cursor, first - cursor), false,
                                             Spec::has_images);
            }
            cursor = first + count;
        }
        if (cursor < all.size()) {
            texture_cache.FillImageViews(all.subspan(cursor), false, Spec::has_images);
        }
        if (texture_cache.ImageViewRemovalSerial() != removal_before) {
            // A view went away while the pieces resolved: ids taken before may be gone with it.
            texture_cache.FillImageViews(all, false, Spec::has_images);
            std::ranges::fill(reused, false);
        }
        for (size_t i = 0; i < array_ranges.size(); ++i) {
            if (reused[i]) {
                g_view_range_hits.fetch_add(1, std::memory_order_relaxed);
            } else {
                g_view_range_misses.fetch_add(1, std::memory_order_relaxed);
                const auto [first, count] = array_ranges[i];
                range_distinct[i] = texture_cache.KeepImageViewRange(
                    all.subspan(first, count), key_at(first), &range_fill[i]);
            }
        }
    };
    if (resolve_in_full) {
        Profile::Scope scope{Profile::Zone::FillImageViews};
        if (memo_hit && verify_memo) {
            texture_cache.LogPrepares(&full_prepared, false);
        }
        if (!array_ranges.empty()) {
            fill_with_kept_arrays();
        } else {
            texture_cache.FillImageViews(std::span(views.data(), views.size()), false,
                                         Spec::has_images);
        }
        if (memo_hit && verify_memo) {
            texture_cache.LogPrepares(nullptr, false);
            // The dry memo pass skipped PrepareImage, and guest memory can change while the
            // full resolve runs: drop the memo hit when preparing deleted images or the inputs
            // moved since ResolveMemoizedTextures.
            if (!texture_cache.TextureMemoStillHolds(
                    texture_memo, std::span(handle_addresses.data(), handle_addresses.size()))) {
                texture_memo.valid = false;
                memo_hit = false;
            }
        }
    }
    // Every texture handle read out of guest memory, every sampler and view filled.
    ::Eden::Performance::Mark(::Eden::Performance::cfg_read, since);
    long long since_bind = ::Eden::Performance::MarkStart();    if (use_memo) {
        if (!memo_hit) {
            Count(g_memo_misses);
            // A pipeline whose draws keep changing textures stops paying for a memo nobody uses.
            if (++texture_memo.misses <= 8 || (texture_memo.misses & 15) == 0) {
                texture_cache.MemoizeTextures(texture_memo,
                                              std::span(handle_reads.data(), handle_reads.size()),
                                              std::span(views.data(), views.size()),
                                              std::span(samplers.data(), samplers.size()));
            }
        } else {
            texture_memo.misses = 0;
            Count(g_memo_hits);
        }
        if (memo_hit && verify_memo) {
            // Bindings alone miss what the paths do to the images (#904 prepared the null one).
            for (auto* const prepared : {&memo_prepared, &full_prepared}) {
                std::ranges::sort(*prepared);
                prepared->erase(std::unique(prepared->begin(), prepared->end()), prepared->end());
            }
            const bool same =
                std::ranges::equal(views, memo_views,
                                   [](const auto& lhs, const auto& rhs) {
                                       return lhs.index == rhs.index && lhs.id == rhs.id;
                                   }) &&
                std::ranges::equal(samplers, memo_samplers) && memo_prepared == full_prepared;
            if (!same) {
                Count(g_memo_mismatches);
                LOG_ERROR(Render_Vulkan,
                          "Texture memo: pipeline {:016x} resolved other views, samplers or "
                          "prepared images than its memo",
                          key.Hash());
            }
        }
        ReportTextureMemo();
    }
    const u64 bound_view_serial = texture_cache.ImageViewRemovalSerial();
    if (RecordingSampledTextures() || DrawReuseProbeEnabled() ||
        VideoCommon::DrawStateStats::Enabled()) {
        sampled_images.clear();
        size_t view_index{};
        size_t sampler_index{};
        for (size_t stage = 0; stage < Spec::enabled_stages.size(); ++stage) {
            if (!Spec::enabled_stages[stage]) {
                continue;
            }
            const Shader::Info& info{stage_infos[stage]};
            if constexpr (Spec::has_texture_buffers) {
                view_index += Shader::NumDescriptors(info.texture_buffer_descriptors);
            }
            if constexpr (Spec::has_image_buffers) {
                view_index += Shader::NumDescriptors(info.image_buffer_descriptors);
            }
            const u32 textures = Shader::NumDescriptors(info.texture_descriptors);
            for (u32 texture = 0; texture < textures; ++texture, ++view_index, ++sampler_index) {
                sampled_images.push_back({static_cast<u32>(stage), views[view_index].index,
                                          views[view_index].id, samplers[sampler_index]});
            }
            if constexpr (Spec::has_images) {
                view_index += Shader::NumDescriptors(info.image_descriptors);
            }
        }
    }
    if (captured_delta) {
        const auto same_view = [](const VideoCommon::ImageViewInOut& lhs,
                                  const VideoCommon::ImageViewInOut& rhs) {
            return lhs.index == rhs.index && lhs.id == rhs.id;
        };
        if (std::exchange(verify_delta, false)) {
            delta_mismatch = !delta_views_valid ||
                             !std::ranges::equal(views, delta_views, same_view) ||
                             !std::ranges::equal(samplers, delta_samplers);
        }
        delta_views.assign(views.begin(), views.end());
        delta_samplers.assign(samplers.begin(), samplers.end());
        configured_stages = Spec::enabled_stages;
        delta_views_valid = true;
        kept_images_valid = false;
        kept_image_entries.clear();
    }

    if constexpr (Spec::has_texture_buffers || Spec::has_image_buffers) {
        VideoCommon::ImageViewInOut* texture_buffer_it{views.data()};
        const auto bind_stage_info{[&](size_t stage) LAMBDA_FORCEINLINE {
            size_t index{};
            const auto add_buffer{[&](const auto& desc) {
                constexpr bool is_image = std::is_same_v<decltype(desc), const ImageBufferDescriptor&>;
                for (u32 i = 0; i < desc.count; ++i) {
                    bool is_written{false};
                    if constexpr (is_image) {
                        is_written = desc.is_written;
                    }
                    ImageView& image_view{texture_cache.GetImageView(texture_buffer_it->id)};
                    PixelFormat format{image_view.format};
                    if constexpr (is_image) {
                        if (const auto explicit_format{PixelFormatFromImageFormat(desc.format)}) {
                            format = *explicit_format;
                        }
                    }
                    buffer_cache.BindGraphicsTextureBuffer(stage, index, image_view.GpuAddr(),
                                                           image_view.BufferSize(), format,
                                                           is_written, is_image);
                    ++index;
                    ++texture_buffer_it;
                }
            }};
            buffer_cache.UnbindGraphicsTextureBuffers(stage);

            const Shader::Info& info{stage_infos[stage]};
            if constexpr (Spec::has_texture_buffers) {
                for (const auto& desc : info.texture_buffer_descriptors) {
                    add_buffer(desc);
                }
            }
            if constexpr (Spec::has_image_buffers) {
                for (const auto& desc : info.image_buffer_descriptors) {
                    add_buffer(desc);
                }
            }
            texture_buffer_it += Shader::NumDescriptors(info.texture_descriptors);
            if constexpr (Spec::has_images) {
                texture_buffer_it += Shader::NumDescriptors(info.image_descriptors);
            }
        }};
        Profile::Scope scope{Profile::Zone::TextureBuffers};
        if constexpr (Spec::enabled_stages[0]) {
            bind_stage_info(0);
        }
        if constexpr (Spec::enabled_stages[1]) {
            bind_stage_info(1);
        }
        if constexpr (Spec::enabled_stages[2]) {
            bind_stage_info(2);
        }
        if constexpr (Spec::enabled_stages[3]) {
            bind_stage_info(3);
        }
        if constexpr (Spec::enabled_stages[4]) {
            bind_stage_info(4);
        }
    } else {
        if constexpr (Spec::enabled_stages[0]) {
            buffer_cache.UnbindGraphicsTextureBuffers(0);
        }
        if constexpr (Spec::enabled_stages[1]) {
            buffer_cache.UnbindGraphicsTextureBuffers(1);
        }
        if constexpr (Spec::enabled_stages[2]) {
            buffer_cache.UnbindGraphicsTextureBuffers(2);
        }
        if constexpr (Spec::enabled_stages[3]) {
            buffer_cache.UnbindGraphicsTextureBuffers(3);
        }
        if constexpr (Spec::enabled_stages[4]) {
            buffer_cache.UnbindGraphicsTextureBuffers(4);
        }
    }

    // The texture-buffer loop over every enabled stage.
    ::Eden::Performance::Mark(::Eden::Performance::bind_tbo, since_bind);
    if (regs.transform_feedback_enabled != 0) {
        scheduler.RequestOutsideRenderPassOperationContext();
    }

    const u64 geometry_tick = scheduler.CurrentTick();
    {
        Profile::Scope scope{Profile::Zone::UpdateBuffers};
        const BufferArena::SideScope side;
        buffer_cache.UpdateGraphicsBuffers(is_indexed);
        buffer_cache.BindHostGeometryBuffers(is_indexed);
    }

    {
        Profile::Scope scope{Profile::Zone::DescriptorAcquire};
        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries, uses_descriptor_buffer);
    }

    RescalingPushConstant rescaling;
    RenderAreaPushConstant render_area;
    const VideoCommon::SamplerId* samplers_it{samplers.data()};
    const VideoCommon::ImageViewInOut* views_it{views.data()};
    size_t fragment_entry{};
    SeparateArrayRefs separate_refs{.arrays = {}, .draw = NextSeparateDraw()};
    if (range_fill.size() == array_ranges.size()) {
        for (size_t i = 0; i < array_ranges.size(); ++i) {
            if (range_in_set1[i]) {
                // Only arrays from the handle cache: its key covers their samplers too.
                separate_refs.keys.push_back(key_at(array_ranges[i].first) != 0 ? range_fill[i]
                                                                                : 0);
            }
        }
    }
    const auto prepare_stage{[&](size_t stage) LAMBDA_FORCEINLINE {
        {
            Profile::Scope scope{Profile::Zone::BindStageBuffers};
            const BufferArena::SideScope side;
            buffer_cache.BindHostStageBuffers(stage);
        }
        {
            Profile::Scope scope{Profile::Zone::PushDescriptors};
            const size_t first_entry = guest_descriptor_queue.UpdateCount();
            if (stage == 4) {
                fragment_entry = first_entry;
            }
            PushImageDescriptors(texture_cache, guest_descriptor_queue, stage_infos[stage],
                                 rescaling, samplers_it, views_it,
                                 stage_separates[stage] ? &separate_refs : nullptr);
            if (captured_delta) {
                KeepImageDescriptors(stage, first_entry);
            }
        }
        const auto& info{stage_infos[stage]};
        if (info.uses_render_area) {
            render_area.uses_render_area = true;
            // Switch 2 titles may never program the surface clip; use colour target 0 then.
            const u32 clip_width = regs.surface_clip.width, clip_height = regs.surface_clip.height;
            const bool clip_set = clip_width != 0 && clip_height != 0;
            render_area.words = {static_cast<float>(clip_set ? clip_width : u32{regs.rt[0].width}),
                                 static_cast<float>(clip_set ? clip_height : u32{regs.rt[0].height})};
        }
    }};
    if constexpr (Spec::enabled_stages[0]) {
        prepare_stage(0);
    }
    if constexpr (Spec::enabled_stages[1]) {
        prepare_stage(1);
    }
    if constexpr (Spec::enabled_stages[2]) {
        prepare_stage(2);
    }
    if constexpr (Spec::enabled_stages[3]) {
        prepare_stage(3);
    }
    if constexpr (Spec::enabled_stages[4]) {
        prepare_stage(4);
    }
    if (!BindSeparateSet(separate_refs)) {
        kept_images_valid = false;
        return false;
    }
    if (captured_delta) {
        kept_rescaling = rescaling.Data();
        kept_scale_epoch = texture_cache.ScaleEpoch();
        kept_images_valid = true;
        delta_separate_set = current_separate_set;
    }
    if (buffer_cache.any_buffer_uploaded) {
        buffer_cache.runtime.PostCopyBarrier();
        buffer_cache.any_buffer_uploaded = false;
    }
    bool mesh_reads_target{};
    {
        Profile::Scope scope{Profile::Zone::RenderTargets};
        texture_cache.UpdateRenderTargets(false);
        const std::span<const VideoCommon::ImageViewInOut> view_span{views.data(), views.size()};
        // Which images the draw samples, each array's views once: the same answers for the
        // checks below, which ask only that.
        boost::container::small_vector<VideoCommon::ImageViewInOut, 160> sampled_views;
        std::span<const VideoCommon::ImageViewInOut> sampled_span{view_span};
        if (!range_distinct.empty() &&
            std::ranges::none_of(range_distinct, [](const auto* list) { return list == nullptr; })) {
            u32 cursor{};
            for (size_t i = 0; i < array_ranges.size(); ++i) {
                const auto [first, count] = array_ranges[i];
                sampled_views.insert(sampled_views.end(), view_span.begin() + cursor,
                                     view_span.begin() + first);
                sampled_views.insert(sampled_views.end(), range_distinct[i]->begin(),
                                     range_distinct[i]->end());
                cursor = first + count;
            }
            sampled_views.insert(sampled_views.end(), view_span.begin() + cursor, view_span.end());
            sampled_span = {sampled_views.data(), sampled_views.size()};
        }
        const bool samples_target = texture_cache.SamplesRenderTarget(sampled_span);
        configure_sampled_target = samples_target;
        mesh_reads_target = HoistsMeshDispatches() && scheduler.HasHoistSlot() && samples_target;
        texture_cache.CheckFeedbackLoop(sampled_span, bound_view_serial);
        const bool views_retired = bound_view_serial != texture_cache.ImageViewRemovalSerial();
        const auto fragment_arrays = std::span(range_distinct.data(), range_distinct.size())
                                         .subspan((std::min)(fragment_range_start,
                                                             range_distinct.size()));
        if (!CheckColorFeedbackLoop(view_span, Spec::enabled_stages, fragment_entry, views_retired,
                                    fragment_arrays)) {
            return false;
        }
        if (scheduler.HasFragmentBarrier() &&
            (scheduler.RenderPassHasStores() || views_retired || samples_target)) {
            scheduler.RequestOutsideRenderPassOperationContext();
        }
    }
    if (IsBuilt() && (!pipeline || build->Failed())) {
        return false;
    }
    if (scheduler.CurrentTick() != geometry_tick) {
        const BufferArena::SideScope side;
        buffer_cache.BindHostGeometryBuffers(is_indexed);
        if (buffer_cache.any_buffer_uploaded) {
            buffer_cache.runtime.PostCopyBarrier();
            buffer_cache.any_buffer_uploaded = false;
        }
    }
    Profile::Scope scope{Profile::Zone::ConfigureDraw};
    const bool configured = ConfigureDraw(rescaling, render_area, deferred, mesh_reads_target);
    if (configured &&
        VideoCommon::SameState::ConfigureGateApplies(
            same_configure, deferred != nullptr, VideoCommon::GpuSplit::CanReuseDrawState())) {
        configure_gate.Record(CurrentConfigureState(is_indexed), scheduler.RecordingEpoch(),
                              scheduler.RenderPassSerial());
    }
    return configured;
}

void GraphicsPipeline::CheckVertexReads() const {
    const auto& regs{maxwell3d->regs};
    u32 reads{static_vertex_reads};
    if (key.state.dynamic_vertex_input) {
        const u32 max_attributes = device.GetMaxVertexInputAttributes();
        const u32 loads = max_attributes >= Maxwell::NumVertexAttributes
                              ? vertex_generic_loads
                              : vertex_generic_loads & ((1U << max_attributes) - 1);
        reads = VertexBuffersRead(regs.vertex_attrib_format, loads,
                                  static_cast<u32>((std::min)(
                                      Maxwell::NumVertexArrays,
                                      static_cast<size_t>(device.GetMaxVertexInputBindings()))));
    }
    if (reads == 0) {
        return;
    }
    u32 disabled{};
    for (size_t index = 0; index < Maxwell::NumVertexArrays; ++index) {
        disabled |= (regs.vertex_streams[index].enable == 0 ? 1U : 0U) << index;
    }
    buffer_cache.runtime.Arena().CheckVertexReads({
        .pipeline = key.Hash(),
        .vertex = key.unique_hashes[1],
        .fragment = key.unique_hashes[5],
        .reads = reads,
        .enabled = buffer_cache.EnabledVertexBuffersMask(),
        .disabled = disabled,
    });
}

bool GraphicsPipeline::DeltaImagesChange() const noexcept {
    return texture_cache.SampledViewsChange(delta_views);
}

bool GraphicsPipeline::ComputedHandlesChanged() const {
    for (const ComputedHandle& handle : delta_computed_handles) {
        const Shader::Info& info{stage_infos[handle.stage]};
        const auto& cbufs{maxwell3d->state.shader_stages[handle.stage].const_buffers};
        u32 program{};
        switch (handle.kind) {
        case TextureBuffer:
            program = info.texture_buffer_descriptors[handle.descriptor].handle_program;
            break;
        case ImageBuffer:
            program = info.image_buffer_descriptors[handle.descriptor].handle_program;
            break;
        case Texture:
            program = info.texture_descriptors[handle.descriptor].handle_program;
            break;
        default:
            program = info.image_descriptors[handle.descriptor].handle_program;
            break;
        }
        // Each element as ConfigureImpl computes it (EvaluateTextureHandles gives the values
        // EvaluateTextureHandle does, reading the words the elements share once).
        bool changed{};
        VideoCommon::EvaluateTextureHandles(
            info, program, *gpu_memory,
            [&](u32 cbuf) -> GPUVAddr {
                return cbuf < cbufs.size() && cbufs[cbuf].enabled ? cbufs[cbuf].address
                                                                  : GPUVAddr{};
            },
            device.GetStorageBufferAlignment(), handle.count, [&](u32 element, u32 value) {
                changed |= value != delta_computed_values[handle.first_value + element];
            });
        if (changed) {
            return true;
        }
    }
    return false;
}

bool GraphicsPipeline::ConfigureDelta(bool is_indexed, std::optional<PreparedBinding>* deferred) {
    namespace Profile = VideoCommon::Nx2Profile;
    configure_gate.Reset();
    configure_sampled_target = false;
    const u64 bound_view_serial = texture_cache.ImageViewRemovalSerial();
    // ConfigureImpl without reading handles and resolving image views, samplers and texture
    // buffers: the buffers are resolved, synchronized and bound as it does.
    buffer_cache.SetUniformBuffersState(enabled_uniform_buffer_masks, &uniform_buffer_sizes);
    {
        Profile::Scope scope{Profile::Zone::ReadHandles};
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            if (!configured_stages[stage]) {
                continue;
            }
            buffer_cache.UnbindGraphicsStorageBuffers(stage);
            size_t ssbo_index{};
            for (const auto& desc : stage_infos[stage].storage_buffers_descriptors) {
                ASSERT(desc.count == 1);
                buffer_cache.BindGraphicsStorageBuffer(stage, ssbo_index, desc.cbuf_index,
                                                       desc.cbuf_offset, desc.is_written,
                                                       desc.indirect_offset);
                ++ssbo_index;
            }
        }
    }
    const u64 geometry_tick = scheduler.CurrentTick();
    {
        Profile::Scope scope{Profile::Zone::UpdateBuffers};
        const BufferArena::SideScope side;
        buffer_cache.UpdateGraphicsBuffers(is_indexed);
        buffer_cache.BindHostGeometryBuffers(is_indexed);
    }
    {
        Profile::Scope scope{Profile::Zone::DescriptorAcquire};
        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries, uses_descriptor_buffer);
    }
    const auto& regs{maxwell3d->regs};
    RescalingPushConstant rescaling;
    RenderAreaPushConstant render_area;
    const VideoCommon::SamplerId* samplers_it{delta_samplers.data()};
    const VideoCommon::ImageViewInOut* views_it{delta_views.data()};
    size_t fragment_entry{};
    // Push the entries kept for delta_views instead of resolving every view and sampler again;
    // with EDEN_NX2_DELTA_DESCRIPTORS_VERIFY resolve them and compare.
    const bool kept_usable = kept_images_valid && kept_scale_epoch == texture_cache.ScaleEpoch() &&
                             texture_cache.GetRuntime().OcarinaFsrLodBias() == 0.0f;
    current_separate_set = delta_separate_set.lock();
    const bool replay_images = kept_usable && !DeltaDescriptorsVerify() &&
                               (!separate_set_layout || current_separate_set);
    SeparateArrayRefs delta_separate_refs{.arrays = {}, .draw = NextSeparateDraw()};
    struct Kept {
        std::vector<DescriptorUpdateEntry> entries;
        std::array<std::pair<u32, u32>, NUM_STAGES> ranges;
        std::array<u32, Shader::Backend::SPIRV::NUM_TEXTURE_AND_IMAGE_SCALING_WORDS> rescaling;
        std::shared_ptr<SeparateArraySet> separate;
    };
    std::optional<Kept> verify_kept;
    if (!replay_images) {
        if (kept_usable && DeltaDescriptorsVerify()) {
            verify_kept.emplace(std::move(kept_image_entries), kept_image_ranges, kept_rescaling,
                                current_separate_set);
        }
        kept_images_valid = false;
        kept_image_entries.clear();
    }
    for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
        if (!configured_stages[stage]) {
            continue;
        }
        {
            Profile::Scope scope{Profile::Zone::BindStageBuffers};
            const BufferArena::SideScope side;
            buffer_cache.BindHostStageBuffers(stage);
        }
        if (stage == 4) {
            fragment_entry = guest_descriptor_queue.UpdateCount();
        }
        if (replay_images) {
            Profile::Scope scope{Profile::Zone::PushDescriptors};
            const auto [first, count] = kept_image_ranges[stage];
            guest_descriptor_queue.AddEntries({kept_image_entries.data() + first, count});
        } else {
            Profile::Scope scope{Profile::Zone::PushDescriptors};
            const size_t first_entry = guest_descriptor_queue.UpdateCount();
            PushImageDescriptors(texture_cache, guest_descriptor_queue, stage_infos[stage],
                                 rescaling, samplers_it, views_it,
                                 stage_separates[stage] ? &delta_separate_refs : nullptr);
            KeepImageDescriptors(stage, first_entry);
        }
        if (stage_infos[stage].uses_render_area) {
            render_area.uses_render_area = true;
            const u32 clip_width = regs.surface_clip.width, clip_height = regs.surface_clip.height;
            const bool clip_set = clip_width != 0 && clip_height != 0;
            render_area.words = {static_cast<float>(clip_set ? clip_width : u32{regs.rt[0].width}),
                                 static_cast<float>(clip_set ? clip_height : u32{regs.rt[0].height})};
        }
    }
    if (!replay_images) {
        if (!BindSeparateSet(delta_separate_refs)) {
            return false;
        }
        delta_separate_set = current_separate_set;
    }
    if (replay_images) {
        rescaling.Assign(kept_rescaling);
        ++delta_descriptor_stats.replayed;
    } else {
        kept_rescaling = rescaling.Data();
        kept_scale_epoch = texture_cache.ScaleEpoch();
        kept_images_valid = true;
        ++delta_descriptor_stats.pushed;
        if (verify_kept) {
            ++delta_descriptor_stats.verified;
            const auto same_image = [](const VkDescriptorImageInfo& lhs,
                                       const VkDescriptorImageInfo& rhs) {
                return lhs.sampler == rhs.sampler && lhs.imageView == rhs.imageView &&
                       lhs.imageLayout == rhs.imageLayout;
            };
            const bool separate_matches =
                !verify_kept->separate ||
                (current_separate_set &&
                 std::ranges::equal(verify_kept->separate->images, current_separate_set->images,
                                    same_image));
            if ((verify_kept->ranges != kept_image_ranges ||
                 verify_kept->rescaling != kept_rescaling || !separate_matches ||
                 !std::ranges::equal(verify_kept->entries, kept_image_entries, same_image,
                                     &DescriptorUpdateEntry::image,
                                     &DescriptorUpdateEntry::image)) &&
                delta_descriptor_stats.mismatches++ < 16) {
                LOG_ERROR(Render_Vulkan,
                          "Delta descriptors verify: pipeline {:016x} resolved other image "
                          "descriptors or rescaling words than the previous draw",
                          key.Hash());
            }
        }
    }
    ReportDeltaDescriptors();
    if (buffer_cache.any_buffer_uploaded) {
        buffer_cache.runtime.PostCopyBarrier();
        buffer_cache.any_buffer_uploaded = false;
    }
    bool mesh_reads_target{};
    {
        Profile::Scope scope{Profile::Zone::RenderTargets};
        texture_cache.UpdateRenderTargets(false);
        const std::span<const VideoCommon::ImageViewInOut> view_span{delta_views};
        mesh_reads_target = HoistsMeshDispatches() && scheduler.HasHoistSlot() &&
                            texture_cache.SamplesRenderTarget(view_span);
        texture_cache.CheckFeedbackLoop(view_span, bound_view_serial);
        const bool views_retired = bound_view_serial != texture_cache.ImageViewRemovalSerial();
        if (!CheckColorFeedbackLoop(view_span, configured_stages, fragment_entry, views_retired)) {
            return false;
        }
        if (scheduler.HasFragmentBarrier() &&
            (scheduler.RenderPassHasStores() || views_retired ||
             texture_cache.SamplesRenderTarget(view_span))) {
            scheduler.RequestOutsideRenderPassOperationContext();
        }
    }
    if (IsBuilt() && (!pipeline || build->Failed())) {
        return false;
    }
    if (scheduler.CurrentTick() != geometry_tick) {
        const BufferArena::SideScope side;
        buffer_cache.BindHostGeometryBuffers(is_indexed);
        if (buffer_cache.any_buffer_uploaded) {
            buffer_cache.runtime.PostCopyBarrier();
            buffer_cache.any_buffer_uploaded = false;
        }
    }
    Profile::Scope scope{Profile::Zone::ConfigureDraw};
    return ConfigureDraw(rescaling, render_area, deferred, mesh_reads_target);
}

void GraphicsPipeline::KeepImageDescriptors(size_t stage, size_t first_entry) {
    const DescriptorUpdateEntry* const entries = guest_descriptor_queue.UpdateData();
    const size_t end_entry = guest_descriptor_queue.UpdateCount();
    kept_image_ranges[stage] = {static_cast<u32>(kept_image_entries.size()),
                                static_cast<u32>(end_entry - first_entry)};
    kept_image_entries.insert(kept_image_entries.end(), entries + first_entry,
                              entries + end_entry);
}

bool GraphicsPipeline::CheckColorFeedbackLoop(
    std::span<const VideoCommon::ImageViewInOut> views,
    const std::array<bool, NUM_STAGES>& stages, size_t fragment_entry, bool views_retired,
    std::span<const std::vector<VideoCommon::ImageViewInOut>* const> fragment_arrays) {
    if (!stages[4] || mesh_emulation || writes_images || !texture_cache.HasA2B10G10R10ColorRT()) {
        return true;
    }
    constexpr auto format = VideoCore::Surface::PixelFormat::A2B10G10R10_UNORM;
    boost::container::small_vector<const ImageView*, 8> attachments;
    for (const auto id : texture_cache.GetRenderTargets().color_buffer_ids) {
        if (id) {
            const auto& attachment = texture_cache.GetImageView(id);
            if (attachment.format == format && attachment.Samples() == VK_SAMPLE_COUNT_1_BIT) {
                attachments.push_back(&attachment);
            }
        }
    }
    if (attachments.empty()) {
        return true;
    }
    const auto matches = [](const ImageView& sampled, const ImageView& attachment) {
        return sampled.format == format && sampled.ImageHandle() == attachment.ImageHandle() &&
               sampled.range == attachment.range;
    };
    const auto samples_attachment = [&](const auto& view) {
        return view.id && std::ranges::any_of(attachments, [&](const ImageView* attachment) {
            return matches(texture_cache.GetImageView(view.id), *attachment);
        });
    };
    size_t view_index{};
    size_t separate_entry{};
    for (size_t stage = 0; stage < 4; ++stage) {
        if (!stages[stage]) {
            continue;
        }
        const auto& info = stage_infos[stage];
        view_index += Shader::NumDescriptors(info.texture_buffer_descriptors) +
                      Shader::NumDescriptors(info.image_buffer_descriptors) +
                      Shader::NumDescriptors(info.texture_descriptors) +
                      Shader::NumDescriptors(info.image_descriptors);
        if (stage_separates[4] && stage_separates[stage]) {
            for (const auto& desc : info.texture_descriptors) {
                if (Shader::IsSeparateTextureArray(desc)) {
                    separate_entry += desc.count;
                }
            }
        }
    }
    const auto& info = stage_infos[4];
    view_index += Shader::NumDescriptors(info.texture_buffer_descriptors) +
                  Shader::NumDescriptors(info.image_buffer_descriptors);
    boost::container::small_vector<std::pair<size_t, VkImageView>, 4> feedback;
    using Snapshot = std::pair<VideoCommon::ImageViewId, VkImageView>;
    boost::container::small_vector<Snapshot, 4> snapshots;
    size_t array_index{};
    for (const auto& desc : info.texture_descriptors) {
        const bool separate = stage_separates[4] && Shader::IsSeparateTextureArray(desc);
        size_t& entry = separate ? separate_entry : fragment_entry;
        const auto* distinct =
            desc.count >= HANDLE_ARRAY_MIN_COUNT && array_index < fragment_arrays.size()
                ? fragment_arrays[array_index++]
                : nullptr;
        if (desc.type != Shader::TextureType::Color2D || desc.is_depth ||
            (separate && distinct && !views_retired &&
             std::ranges::none_of(*distinct, samples_attachment))) {
            view_index += desc.count;
            entry += desc.count;
            continue;
        }
        for (u32 element = 0; element < desc.count; ++element, ++view_index, ++entry) {
            const auto id = views[view_index].id;
            if (!id) {
                continue;
            }
            const ImageView* const sampled = views_retired ? texture_cache.TryGetImageView(id)
                                                           : &texture_cache.GetImageView(id);
            if (!sampled || sampled->format != format) {
                continue;
            }
            // A reused slot or fallback descriptor can refer to a different Vulkan view.
            const VkImageView original = separate ? current_separate_set->images[entry].imageView
                : guest_descriptor_queue.UpdateData()[entry].image.imageView;
            if (!original || original != sampled->Handle(desc.type)) {
                continue;
            }
            VkImageView snapshot{};
            const auto found = std::ranges::find(snapshots, id, &Snapshot::first);
            if (found != snapshots.end()) {
                snapshot = found->second;
            } else {
                for (const auto* attachment : attachments) {
                    if (matches(*sampled, *attachment) &&
                        (snapshot = texture_cache.GetRuntime().ResolveColorFeedback(*sampled,
                                                                                    *attachment))) {
                        snapshots.emplace_back(id, snapshot);
                        break;
                    }
                }
            }
            if (snapshot) {
                if (separate) {
                    feedback.emplace_back(entry, snapshot);
                } else {
                    guest_descriptor_queue.ReplaceSampledImage(entry, snapshot);
                }
            }
        }
    }
    if (!feedback.empty()) {
        current_separate_set = GetSeparateSetCache(*separate_pool)
                                   .WithFeedback(device, scheduler, separate_set_layout,
                                                 separate_arrays, *current_separate_set, feedback);
        return current_separate_set != nullptr;
    }
    return true;
}

/// Writes the descriptors the stages queued and the push constants, then records the draw's state
/// and bindings. Returns false, and the draw is skipped, when the queued descriptor count does not
/// match the pipeline or no descriptor memory can be reserved.
bool GraphicsPipeline::ConfigureDraw(const RescalingPushConstant& rescaling,
                                     const RenderAreaPushConstant& render_area,
                                     std::optional<PreparedBinding>* deferred,
                                     bool mesh_reads_target) {
    if (guest_descriptor_queue.HasRejectedTexelBuffer()) {
        return false;
    }
    if (const Framebuffer* const framebuffer = texture_cache.GetFramebuffer();
        framebuffer && framebuffer->MissesAttachment()) {
        return false;
    }
    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {
        LOG_CRITICAL(Render_Vulkan, "Graphics descriptor count mismatch: expected {}, got {}",
                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());
        return false;
    }
    const DescriptorUpdateEntry* const descriptor_data{guest_descriptor_queue.UpdateData()};

    VkDeviceSize descriptor_buffer_offset{};
    u32 descriptor_buffer_chunk{};
    if (descriptor_set_layout && uses_descriptor_buffer) {
        const auto* const entries = static_cast<const DescriptorUpdateEntry*>(descriptor_data);
        const bool reuse_allocation =
            last_descriptor_buffer_generation == descriptor_buffer_ring.CurrentGeneration() &&
            last_descriptor_payload.size() == num_descriptor_entries &&
            std::memcmp(last_descriptor_payload.data(), entries,
                        num_descriptor_entries * sizeof(DescriptorUpdateEntry)) == 0;
        if (reuse_allocation) {
            descriptor_buffer_offset = last_descriptor_buffer_offset;
            descriptor_buffer_chunk = last_descriptor_buffer_chunk;
            descriptor_buffer_ring.TouchFrame(scheduler);
        } else {
            const DescriptorBufferRing::Allocation alloc{
                descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};
            if (!alloc.host) {
                LOG_DEBUG(Render_Vulkan, "Failed to reserve descriptor memory, skipping draw");
                return false;
            }
            WriteDescriptorBuffer(device, descriptor_buffer_layout, entries, alloc.host);
            descriptor_buffer_offset = alloc.offset;
            descriptor_buffer_chunk = alloc.chunk;
            last_descriptor_buffer_offset = alloc.offset;
            last_descriptor_buffer_chunk = alloc.chunk;
            last_descriptor_buffer_generation = alloc.generation;
            last_descriptor_payload.assign(entries, entries + num_descriptor_entries);
        }
    }

    // The draws the emulation's dispatch commits (a descriptor set and arguments per chunk), for
    // the draw command it feeds. Where dispatches are hoisted, a later one of this pipeline can
    // run before an earlier draw reads them, so each pair has a cell of its own; elsewhere the
    // pipeline's member does.
    std::shared_ptr<MeshEmulationDraws> draws_cell;
    if (mesh_emulation) {
        // The mesh program runs as a compute dispatch outside the render pass and writes the
        // triangles the draw then reads; both use the descriptor sets committed here.
        if (HoistsMeshDispatches()) {
            draws_cell = std::make_shared<MeshEmulationDraws>();
        }
        auto dispatch = [this, draws_cell, descriptor_data, chunks = std::move(mesh_chunks),
                         rescaling_data = rescaling.Data(),
                         is_rescaling = texture_cache.IsRescaling(),
                         uses_render_area = render_area.uses_render_area,
                         render_area_data = render_area.words](vk::CommandBuffer cmdbuf) {
            MeshEmulationDraws& draws{draws_cell ? *draws_cell : mesh_draws};
            draws.clear();
            const bool has_task{mesh_emulation->has_task};
            if (!pipeline || !mesh_compute_pipeline || build->Failed() || chunks.empty() ||
                (has_task && (!task_compute_pipeline || !distribution_pipeline))) {
                return;
            }
            const auto bind_program_state = [&](VkDescriptorSet descriptor_set, u32 first_group) {
                constexpr VkShaderStageFlags push_stages{VK_SHADER_STAGE_ALL_GRAPHICS |
                                                         VK_SHADER_STAGE_COMPUTE_BIT};
                cmdbuf.PushConstants(pipeline_layout, push_stages, RESCALING_LAYOUT_WORDS_OFFSET,
                                     sizeof(rescaling_data), rescaling_data.data());
                const f32 config_down_factor{Settings::values.resolution_info.down_factor};
                const f32 down_factor{is_rescaling ? config_down_factor : 1.0f};
                cmdbuf.PushConstants(pipeline_layout, push_stages,
                                     RESCALING_LAYOUT_DOWN_FACTOR_OFFSET, sizeof(down_factor),
                                     &down_factor);
                if (uses_render_area) {
                    cmdbuf.PushConstants(pipeline_layout, push_stages,
                                         MESH_EMULATION_RENDER_AREA_OFFSET,
                                         sizeof(render_area_data), &render_area_data);
                }
                cmdbuf.PushConstants(pipeline_layout, push_stages, MESH_EMULATION_BASE_OFFSET,
                                     sizeof(first_group), &first_group);
                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0,
                                          descriptor_set, nullptr);
            };
            const auto memory_barrier = [&](VkAccessFlags src_access, VkAccessFlags dst_access,
                                            VkPipelineStageFlags src_stages,
                                            VkPipelineStageFlags dst_stages) {
                const VkMemoryBarrier barrier{
                    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                    .pNext = nullptr,
                    .srcAccessMask = src_access,
                    .dstAccessMask = dst_access,
                };
                cmdbuf.PipelineBarrier(src_stages, dst_stages, 0, barrier);
            };
            // The scheduler orders earlier compute writes only before the next render pass
            // (COMPUTE -> ALL_GRAPHICS); these dispatches run before it, and the programs read
            // what the game's compute passes wrote (foliage instance lists, for one).
            memory_barrier(VK_ACCESS_MEMORY_WRITE_BIT,
                           VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                           vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            boost::container::small_vector<DescriptorUpdateEntry, 16> entries;
            if (num_descriptor_entries != 0) {
                entries.assign(descriptor_data, descriptor_data + num_descriptor_entries);
            }
            entries.resize(num_descriptor_entries + (has_task ? 4 : 1));
            boost::container::small_vector<VkDescriptorSet, 1> sets;
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE,
                                has_task ? *task_compute_pipeline : *mesh_compute_pipeline);
            for (const auto& chunk : chunks) {
                auto output = entries.begin() + num_descriptor_entries;
                *output++ = chunk.output;
                if (has_task) {
                    std::copy_n(chunk.task_buffers.begin(), 3, output);
                }
                const VkDescriptorSet set{descriptor_allocator.Commit()};
                device.GetLogical().UpdateDescriptorSet(set, *descriptor_update_template,
                                                        entries.data());
                sets.push_back(set);
                bind_program_state(set, chunk.first_group);
                cmdbuf.Dispatch(chunk.groups, 1, 1);
                if (!has_task || chunk.first_group == 0) {
                    draws.push_back({
                        .descriptor_set = set,
                        .args = chunk.task_buffers[2],
                        .vertices = chunk.groups * MeshEmulationVerticesPerGroup(),
                        .primitive_base = chunk.first_group * mesh_emulation->max_primitives,
                    });
                }
            }
            if (has_task) {
                memory_barrier(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                VkDescriptorBufferInfo args{chunks.front().task_buffers[2]};
                const auto& last_args = chunks.back().task_buffers[2];
                args.range = last_args.offset - args.offset + last_args.range;
                cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *distribution_pipeline);
                for (const auto& chunk : chunks) {
                    const VkDescriptorSet set{distribution_allocator.Commit()};
                    auto buffers = chunk.task_buffers;
                    buffers[2] = args;
                    std::array<VkWriteDescriptorSet, 4> writes{};
                    for (u32 binding = 0; binding < buffers.size(); ++binding) {
                        writes[binding] = {
                            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                            .pNext = nullptr,
                            .dstSet = set,
                            .dstBinding = binding,
                            .dstArrayElement = 0,
                            .descriptorCount = 1,
                            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                            .pImageInfo = nullptr,
                            .pBufferInfo = &buffers[binding],
                            .pTexelBufferView = nullptr,
                        };
                    }
                    device.GetLogical().UpdateDescriptorSets(writes, {});
                    const MeshEmulationDistributionConstants constants{
                        .tasks = chunk.groups,
                        .payload_words = mesh_emulation->payload_stride,
                        .capacity_words = static_cast<u32>(chunk.output.range / sizeof(u32)),
                        .block_words = mesh_emulation->block_words,
                        .vertices_per_group = MeshEmulationVerticesPerGroup(),
                        .max_groups = device.GetMaxComputeWorkGroupCount()[0],
                        .args_base_words = static_cast<u32>(
                            (chunk.task_buffers[2].offset - args.offset) / sizeof(u32)),
                    };
                    cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *distribution_layout,
                                              0, set, nullptr);
                    cmdbuf.PushConstants(*distribution_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                         sizeof(constants), &constants);
                    cmdbuf.Dispatch(1, 1, 1);
                    memory_barrier(VK_ACCESS_SHADER_WRITE_BIT,
                                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                                       VK_ACCESS_HOST_READ_BIT,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                                       VK_PIPELINE_STAGE_HOST_BIT);
                }
                cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *mesh_compute_pipeline);
                for (size_t i = 0; i < chunks.size(); ++i) {
                    bind_program_state(sets[i], 0);
                    const auto& chunk_args = chunks[i].task_buffers[2];
                    cmdbuf.DispatchIndirect(chunk_args.buffer, chunk_args.offset);
                }
            }
            memory_barrier(VK_ACCESS_SHADER_WRITE_BIT,
                           VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
        };
        // Ending the render pass for every dispatch reopens it for every draw, which a tile
        // based GPU pays for with a load and a store of the targets. While the pass the previous
        // emulated mesh draw began is still the active one and this draw continues it, nothing
        // but draws of that pass was recorded since, and the dispatch reads none of what they
        // render, so it runs at the slot left before that pass and the pass stays open
        // (Scheduler::OpenHoistSlot). A program that writes buffers or images stays in its
        // place: an earlier draw of the pass could read them.
        const bool hoists{HoistsMeshDispatches() && !writes_storage};
        if (hoists && IsBuilt() && !mesh_reads_target &&
            scheduler.CanHoist(texture_cache.GetFramebuffer())) {
            scheduler.Hoist(std::move(dispatch));
        } else {
            scheduler.RequestOutsideRenderPassOperationContext();
            if (!IsBuilt()) {
                scheduler.Record([this](vk::CommandBuffer) {
                    const VideoCommon::Nx2Profile::Scope scope{
                        VideoCommon::Nx2Profile::Zone::PipelineWait};
                    build->Wait(!worker_only_build);
                });
            }
            scheduler.Record(std::move(dispatch));
            if (hoists) {
                scheduler.OpenHoistSlot();
            }
        }
        pending_mesh_draws = std::move(draws_cell);
    }
    const u64 render_pass = deferred != nullptr ? scheduler.RenderPassSerial() : 0;
    scheduler.RequestRenderpass(texture_cache.GetFramebuffer());
    // The render target update above can finish a tick, so the views this draw binds are stamped
    // for the tick it records in.
    guest_descriptor_queue.RestampTexelViews(buffer_cache.runtime.Arena().Now());
    const bool can_defer = deferred != nullptr && IsBuilt() && !Failed() && !IsMeshPipeline() &&
                           !writes_storage && scheduler.RenderPassSerial() == render_pass &&
                           scheduler.BoundGraphicsPipeline() == this &&
                           (!descriptor_set_layout || num_descriptor_entries != 0);
    const PreparedBinding binding{
        .rescaling = rescaling.Data(),
        .render_area = render_area,
        .descriptor_buffer_offset = descriptor_buffer_offset,
        .descriptor_buffer_chunk = descriptor_buffer_chunk,
        .is_rescaling = texture_cache.IsRescaling(),
        .separate_set = VideoCommon::SameState::HandOffSeparateSet(
            current_separate_set,
            VideoCommon::SameState::ConfigureGateApplies(
                VideoCommon::SameState::SameConfigure(), deferred != nullptr,
                VideoCommon::GpuSplit::CanReuseDrawState())),
    };
    if (can_defer) {
        deferred->emplace(binding);
        (*deferred)->bind_pipeline = scheduler.UpdateGraphicsPipeline(this);
        (*deferred)->down_factor = Settings::values.resolution_info.down_factor;
        if (descriptor_set_layout && !uses_descriptor_buffer && num_descriptor_entries != 0) {
            (*deferred)->descriptors = std::make_shared<const std::vector<DescriptorUpdateEntry>>(
                descriptor_data, descriptor_data + num_descriptor_entries);
        }
    } else {
        RecordBinding(binding, descriptor_data);
    }
    return true;
}

void GraphicsPipeline::RecordPreparedBinding(const PreparedBinding& binding) {
    RecordBinding(binding, binding.descriptors ? binding.descriptors->data() : nullptr);
}

void GraphicsPipeline::RecordMeshEmulationDraw() {
    // The cell of the dispatch ConfigureDraw recorded for this draw, if dispatches are hoisted.
    scheduler.Record([this, draws_cell = std::move(pending_mesh_draws)](vk::CommandBuffer cmdbuf) {
        if (scheduler.GraphicsPipelineMissing()) {
            return;
        }
        const MeshEmulationDraws& draws{draws_cell ? *draws_cell : mesh_draws};
        for (const auto& draw : draws) {
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0,
                                      draw.descriptor_set, nullptr);
            if (draw.args.buffer) {
                cmdbuf.DrawIndirect(draw.args.buffer,
                                    draw.args.offset + MESH_EMULATION_DRAW_ARGS_OFFSET, 1, 0);
            } else {
                if (mesh_emulation->primitive_id_base) {
                    constexpr VkShaderStageFlags stages{VK_SHADER_STAGE_ALL_GRAPHICS |
                                                        VK_SHADER_STAGE_COMPUTE_BIT};
                    cmdbuf.PushConstants(pipeline_layout, stages, MESH_EMULATION_BASE_OFFSET,
                                         sizeof(draw.primitive_base), &draw.primitive_base);
                }
                cmdbuf.Draw(draw.vertices, 1, 0, 0);
            }
        }
    });
}

void GraphicsPipeline::RecordBinding(const PreparedBinding& binding,
                                     const DescriptorUpdateEntry* descriptor_data) {
    if (writes_storage) {
        scheduler.NoteRenderPassStores();
    }
    if (!IsBuilt()) {
        // Wait for the pipeline to be built
        scheduler.Record([this](vk::CommandBuffer) {
            const VideoCommon::Nx2Profile::Scope scope{VideoCommon::Nx2Profile::Zone::PipelineWait};
            const auto begin = std::chrono::steady_clock::now();
            build->Wait(!worker_only_build);
            hold_time_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - begin)
                                       .count(),
                                   std::memory_order::relaxed);
        });
    }
    const bool is_rescaling = binding.is_rescaling;
    const bool update_rescaling{scheduler.UpdateRescaling(is_rescaling, IsMeshPipeline())};
    const bool bind_pipeline = binding.bind_pipeline ? *binding.bind_pipeline
                                                     : scheduler.UpdateGraphicsPipeline(this);
    const bool bind_descriptor_buffer{
        descriptor_set_layout && uses_descriptor_buffer &&
        scheduler.UpdateDescriptorBufferChunk(binding.descriptor_buffer_chunk)};

    // Log graphics pipeline binding
    if (bind_pipeline && GPU::Logging::IsActive() &&
        Settings::values.gpu_log_vulkan_calls.GetValue()) {
        const std::string pipeline_info = fmt::format("hash={:#016x}", key.Hash());
        GPU::Logging::GPULogger::GetInstance().LogPipelineBind(false, pipeline_info);
    }

    bool update_descriptors = true;
    if (descriptor_set_layout && !mesh_emulation && !uses_push_descriptor &&
        !uses_descriptor_buffer) {
        const auto* const entries = static_cast<const DescriptorUpdateEntry*>(descriptor_data);
        update_descriptors =
            bind_pipeline || last_descriptor_payload.size() != num_descriptor_entries ||
            std::memcmp(last_descriptor_payload.data(), entries,
                        num_descriptor_entries * sizeof(DescriptorUpdateEntry)) != 0;
        if (update_descriptors) {
            last_descriptor_payload.assign(entries, entries + num_descriptor_entries);
        }
    }
    const VkShaderStageFlags push_stages =
        mesh_emulation ? VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT
        : IsMeshPipeline()
            ? VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_TASK_BIT_EXT |
                  VK_SHADER_STAGE_MESH_BIT_EXT
            : VK_SHADER_STAGE_ALL_GRAPHICS;
    static_assert(Shader::Backend::SPIRV::NUM_TEXTURE_AND_IMAGE_SCALING_WORDS == 6);
    const bool update_rescaling_words = scheduler.UpdateRescalingWords(
        push_stages, std::span<const u32, 6>{binding.rescaling},
        binding.render_area.uses_render_area || static_cast<bool>(mesh_emulation) || !IsBuilt() ||
            build->Failed());
    if (binding.separate_set) {
        binding.separate_set->Use(scheduler.CurrentTick());
    }
    scheduler.Record([this, descriptor_data, bind_pipeline, update_descriptors, binding,
                      bind_descriptor_buffer, update_rescaling, update_rescaling_words,
                      push_stages](vk::CommandBuffer cmdbuf) {
        if (bind_descriptor_buffer) {
            const VkDescriptorBufferBindingInfoEXT binding_info{
                descriptor_buffer_ring.BindingInfo(binding.descriptor_buffer_chunk)};
            cmdbuf.BindDescriptorBuffersEXT(binding_info);
        }
        if (bind_pipeline) {
            scheduler.SetGraphicsPipelineMissing(!pipeline || build->Failed());
            if (!pipeline || build->Failed()) {
                return;
            }
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, *pipeline);
        }
        if (update_rescaling_words) {
            cmdbuf.PushConstants(pipeline_layout, push_stages, RESCALING_LAYOUT_WORDS_OFFSET,
                                 sizeof(binding.rescaling), binding.rescaling.data());
        }
        if (update_rescaling || mesh_emulation) {
            const f32 config_down_factor = binding.down_factor
                                               ? *binding.down_factor
                                               : Settings::values.resolution_info.down_factor;
            const f32 scale_down_factor{binding.is_rescaling ? config_down_factor : 1.0f};
            cmdbuf.PushConstants(pipeline_layout, push_stages,
                                 RESCALING_LAYOUT_DOWN_FACTOR_OFFSET, sizeof(scale_down_factor),
                                 &scale_down_factor);
        }
        if (binding.render_area.uses_render_area) {
            const u32 offset = mesh_emulation && mesh_emulation->primitive_id_base
                                   ? MESH_EMULATION_RENDER_AREA_OFFSET
                                   : RENDERAREA_LAYOUT_OFFSET;
            cmdbuf.PushConstants(pipeline_layout, push_stages, offset,
                                 sizeof(binding.render_area.words), &binding.render_area.words);
        }
        if (!descriptor_set_layout) {
            return;
        }
        const auto bind_separate_set = [&] {
            if (binding.separate_set) {
                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 1,
                                          binding.separate_set->handle, nullptr);
            }
        };
        if (mesh_emulation || num_descriptor_entries == 0) {
            bind_separate_set();
            return;
        }
        if (uses_descriptor_buffer) {
            const u32 buffer_index{};
            cmdbuf.SetDescriptorBufferOffsetsEXT(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                                 0, buffer_index, binding.descriptor_buffer_offset);
        } else if (uses_push_descriptor) {
            cmdbuf.PushDescriptorSetWithTemplateKHR(*descriptor_update_template, pipeline_layout,
                                                    0, descriptor_data);
        } else if (update_descriptors) {
            const VkDescriptorSet descriptor_set{descriptor_allocator.Commit()};
            const vk::Device& dev{device.GetLogical()};
            dev.UpdateDescriptorSet(descriptor_set, *descriptor_update_template, descriptor_data);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0,
                                      descriptor_set, nullptr);
        }
        bind_separate_set();
    });
}

/// Creates the Vulkan pipeline for `render_pass`. A mesh pipeline without VK_EXT_mesh_shader is
/// built from the mesh emulation's vertex shader as a point, line or triangle list.
void GraphicsPipeline::MakePipeline(VkRenderPass render_pass, Common::ThreadWorker* fragment_workers) {
    if (IsMeshPipeline() && !device.IsExtMeshShaderSupported() && !mesh_emulation) {
        return;
    }
    if (mesh_emulation) {
        // The mesh program (stage 0, or mesh_stage after a task program in stage 0) is built as
        // a compute shader, and so is the task program; the draw uses the vertex shader that
        // reads the mesh program's output.
        // Votes, ballots and shuffles span the guest's 32-thread warp, which a driver may split
        // in compute shaders too (RDNA runs them wave64).
        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT compute_subgroup_size_ci{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT,
            .pNext = nullptr,
            .requiredSubgroupSize = GuestWarpSize,
        };
        // Their binaries are stored under the graphics key, one key per program
        const auto make_compute = [&](VkShaderModule module, VkPipelineLayout layout,
                                      const Shader::Info* info, u64 program) {
            const bool uses_warp_ops{info && (info->orders_warp_shared_memory ||
                                              info->uses_subgroup_vote ||
                                              info->uses_subgroup_invocation_id ||
                                              info->uses_subgroup_shuffles ||
                                              info->uses_subgroup_mask ||
                                              info->uses_quad_shuffles || info->uses_fswzadd)};
            const bool force_warp_size{uses_warp_ops && device.IsExtSubgroupSizeControlSupported() &&
                                       device.IsGuestWarpSizeSupported(VK_SHADER_STAGE_COMPUTE_BIT)};
            const VkComputePipelineCreateInfo compute_ci{
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage{
                    .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .pNext = force_warp_size ? &compute_subgroup_size_ci : nullptr,
                    .flags = 0,
                    .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module = module,
                    .pName = "main",
                    .pSpecializationInfo = nullptr,
                },
                .layout = layout,
                .basePipelineHandle = nullptr,
                .basePipelineIndex = 0,
            };
            return binaries ? binaries->CreateComputePipeline(
                                  compute_ci, *pipeline_cache,
                                  GraphicsRecordKey(key) ^ (program * 0x9e3779b97f4a7c15ULL))
                            : device.GetLogical().CreateComputePipeline(compute_ci,
                                                                        *pipeline_cache);
        };
        // Each object is made once. The build runs again when the driver ran out of memory
        // (RecoverForPipelineRetry): an object an earlier try made is kept, so that the next try
        // makes only what is missing and cannot fail on what it has.
        if (!mesh_vertex_module) {
            mesh_vertex_module = BuildShader(device, mesh_emulation->vertex_spirv);
        }
        if (!mesh_compute_pipeline) {
            mesh_compute_pipeline = make_compute(*spv_modules[mesh_emulation->mesh_stage],
                                                 pipeline_layout,
                                                 &stage_infos[mesh_emulation->mesh_stage], 1);
        }
        if (mesh_emulation->has_task) {
            if (!task_compute_pipeline) {
                task_compute_pipeline =
                    make_compute(*spv_modules[0], pipeline_layout, &stage_infos[0], 2);
            }
            if (!distribution_module) {
                distribution_module = BuildShader(device, mesh_emulation->distribution_spirv);
            }
            if (!distribution_pipeline) {
                distribution_pipeline =
                    make_compute(*distribution_module, *distribution_layout, nullptr, 3);
            }
        }
    }
    FixedPipelineState::DynamicState dynamic{};
    if (!key.state.extended_dynamic_state) {
        dynamic = key.state.dynamic_state;
    } else {
        dynamic.raw1 = key.state.dynamic_state.raw1;
    }
    static_vector<VkVertexInputBindingDescription, 32> vertex_bindings;
    static_vector<VkVertexInputBindingDivisorDescriptionEXT, 32> vertex_binding_divisors;
    static_vector<VkVertexInputAttributeDescription, 32> vertex_attributes;
    if (!key.state.dynamic_vertex_input) {
        const size_t num_vertex_arrays = (std::min)(
            Maxwell::NumVertexArrays, static_cast<size_t>(device.GetMaxVertexInputBindings()));
        for (size_t index = 0; index < num_vertex_arrays; ++index) {
            const bool instanced = key.state.binding_divisors[index] != 0;
            const auto rate =
                instanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            vertex_bindings.push_back({
                .binding = static_cast<u32>(index),
                .stride = key.state.vertex_strides[index],
                .inputRate = rate,
            });
            if (instanced) {
                vertex_binding_divisors.push_back({
                    .binding = static_cast<u32>(index),
                    .divisor = key.state.binding_divisors[index],
                });
            }
        }
        for (size_t index = 0; index < key.state.attributes.size(); ++index) {
            const auto& attribute = key.state.attributes[index];
            if (!attribute.enabled || !stage_infos[0].loads.Generic(index)) {
                continue;
            }
            vertex_attributes.push_back({
                .location = static_cast<u32>(index),
                .binding = attribute.buffer,
                .format = MaxwellToVK::VertexFormat(device, attribute.Type(), attribute.Size()),
                .offset = attribute.offset,
            });
        }
    }
    ASSERT(vertex_attributes.size() <= device.GetMaxVertexInputAttributes());

    VkPipelineVertexInputStateCreateInfo vertex_input_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .vertexBindingDescriptionCount = static_cast<u32>(vertex_bindings.size()),
        .pVertexBindingDescriptions = vertex_bindings.data(),
        .vertexAttributeDescriptionCount = static_cast<u32>(vertex_attributes.size()),
        .pVertexAttributeDescriptions = vertex_attributes.data(),
    };
    const VkPipelineVertexInputDivisorStateCreateInfoEXT input_divisor_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT,
        .pNext = nullptr,
        .vertexBindingDivisorCount = static_cast<u32>(vertex_binding_divisors.size()),
        .pVertexBindingDivisors = vertex_binding_divisors.data(),
    };
    if (!vertex_binding_divisors.empty()) {
        vertex_input_ci.pNext = &input_divisor_ci;
    }
    const bool has_tess_stages = spv_modules[1] || spv_modules[2];
    auto input_assembly_topology = MaxwellToVK::PrimitiveTopology(device, key.state.topology);
    if (input_assembly_topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
        if (!has_tess_stages) {
            LOG_WARNING(Render_Vulkan, "Patch topology used without tessellation, using points");
            input_assembly_topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        }
    } else {
        if (has_tess_stages) {
            // The Vulkan spec requires patch list IA topology be used with tessellation
            // shader stages. Forcing it fixes a crash on some drivers
            LOG_WARNING(Render_Vulkan,
                        "Patch topology not used with tessellation, using patch list");
            input_assembly_topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        }
    }
    const VkPipelineInputAssemblyStateCreateInfo input_assembly_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .topology = input_assembly_topology,
        .primitiveRestartEnable =
        // MoltenVK/Metal always has primitive restart enabled and cannot disable it
        device.IsMoltenVK() ? VK_TRUE :
        (dynamic.primitive_restart_enable != 0 &&
                ((input_assembly_topology != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST &&
                  device.IsTopologyListPrimitiveRestartSupported()) ||
                 SupportsPrimitiveRestart(input_assembly_topology) ||
                 (input_assembly_topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST &&
                  device.IsPatchListPrimitiveRestartSupported()))
            ? VK_TRUE
            : VK_FALSE),
    };
    const VkPipelineTessellationStateCreateInfo tessellation_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .patchControlPoints = std::min(key.state.patch_control_points_minus_one.Value() + 1,
                                       device.GetMaxTessellationPatchSize()),
    };
    std::array<VkViewportSwizzleNV, Maxwell::NumViewports> swizzles;
    std::ranges::transform(key.state.viewport_swizzles, swizzles.begin(), UnpackViewportSwizzle);
    VkPipelineViewportSwizzleStateCreateInfoNV swizzle_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_SWIZZLE_STATE_CREATE_INFO_NV,
        .pNext = nullptr,
        .flags = 0,
        .viewportCount = Maxwell::NumViewports,
        .pViewportSwizzles = swizzles.data(),
    };
    VkPipelineViewportDepthClipControlCreateInfoEXT ndc_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT,
        .pNext = nullptr,
        .negativeOneToOne = key.state.ndc_minus_one_to_one.Value() != 0 ? VK_TRUE : VK_FALSE,
    };
    const u32 num_viewports = std::min<u32>(device.GetMaxViewports(), Maxwell::NumViewports);
    VkPipelineViewportStateCreateInfo viewport_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .viewportCount = num_viewports,
        .pViewports = nullptr,
        .scissorCount = num_viewports,
        .pScissors = nullptr,
    };
    if (device.IsNvViewportSwizzleSupported()) {
        swizzle_ci.pNext = std::exchange(viewport_ci.pNext, &swizzle_ci);
    }
    if (device.IsExtDepthClipControlSupported()) {
        ndc_info.pNext = std::exchange(viewport_ci.pNext, &ndc_info);
    }
    VkPipelineRasterizationStateCreateInfo rasterization_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .depthClampEnable = static_cast<VkBool32>(
            on_far_plane || dynamic.depth_clamp_disabled == 0 ? VK_TRUE : VK_FALSE),
        .rasterizerDiscardEnable =
        static_cast<VkBool32>(dynamic.rasterize_enable == 0 ? VK_TRUE : VK_FALSE),
        .polygonMode =
        MaxwellToVK::PolygonMode(FixedPipelineState::UnpackPolygonMode(key.state.polygon_mode)),
        .cullMode = static_cast<VkCullModeFlags>(
            dynamic.cull_enable ? MaxwellToVK::CullFace(dynamic.CullFace()) : VK_CULL_MODE_NONE),
        .frontFace = MaxwellToVK::FrontFace(dynamic.FrontFace()),
        .depthBiasEnable = (dynamic.depth_bias_enable != 0 ? VK_TRUE : VK_FALSE),
        .depthBiasConstantFactor = 0.0f,
        .depthBiasClamp = 0.0f,
        .depthBiasSlopeFactor = 0.0f,
        .lineWidth = 1.0f,
        // TODO(alekpop): Transfer from regs
    };
    const bool smooth_lines_supported =
        device.IsExtLineRasterizationSupported() && device.SupportsSmoothLines();
    const bool stippled_lines_supported =
        device.IsExtLineRasterizationSupported() && device.SupportsStippledRectangularLines();
    VkPipelineRasterizationLineStateCreateInfoEXT line_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT,
        .pNext = nullptr,
        .lineRasterizationMode = key.state.smooth_lines != 0 && smooth_lines_supported
                                     ? VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH_EXT
                                     : VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT,
        .stippledLineEnable =
            (dynamic.line_stipple_enable && stippled_lines_supported) ? VK_TRUE : VK_FALSE,
        .lineStippleFactor = key.state.line_stipple_factor,
        .lineStipplePattern = static_cast<uint16_t>(key.state.line_stipple_pattern),
    };
    VkPipelineRasterizationConservativeStateCreateInfoEXT conservative_raster{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT,
        .pNext = nullptr,
        .flags = 0,
        .conservativeRasterizationMode = key.state.conservative_raster_enable != 0
                                             ? VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT
                                             : VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
        .extraPrimitiveOverestimationSize = 0.0f,
    };
    const bool supports_provoking_first_mode = device.SupportsProvokingVertexFirstMode();
    const bool supports_provoking_last_mode = device.SupportsProvokingVertexLastMode();
    const bool requested_provoking_last_mode = key.state.provoking_vertex_last != 0;
    const VkProvokingVertexModeEXT provoking_vertex_mode =
        requested_provoking_last_mode
            ? (supports_provoking_last_mode ? VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT
                                            : VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT)
            : (supports_provoking_first_mode ? VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT
                                             : VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT);
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking_vertex{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
        .pNext = nullptr,
        .provokingVertexMode = provoking_vertex_mode,
    };

    if (IsLine(input_assembly_topology) && device.IsExtLineRasterizationSupported()) {
        line_state.pNext = std::exchange(rasterization_ci.pNext, &line_state);
    }
    if (device.IsExtConservativeRasterizationSupported()) {
        conservative_raster.pNext = std::exchange(rasterization_ci.pNext, &conservative_raster);
    }
    if (device.IsExtProvokingVertexSupported()) {
        provoking_vertex.pNext = std::exchange(rasterization_ci.pNext, &provoking_vertex);
    }

    const bool supports_alpha_output = fragment_has_color0_output;
    const bool alpha_to_one_supported = device.SupportsAlphaToOne();
    const VkPipelineMultisampleStateCreateInfo multisample_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .rasterizationSamples = MaxwellToVK::MsaaMode(key.state.msaa_mode),
        .sampleShadingEnable = Settings::values.sample_shading.GetValue() > 0 ? VK_TRUE : VK_FALSE,
        .minSampleShading = f32(Settings::values.sample_shading.GetValue()) / 100.0f,
        .pSampleMask = nullptr,
        .alphaToCoverageEnable =
            supports_alpha_output && key.state.alpha_to_coverage_enabled != 0 ? VK_TRUE : VK_FALSE,
        .alphaToOneEnable = supports_alpha_output && alpha_to_one_supported &&
                           key.state.alpha_to_one_enabled != 0 ? VK_TRUE : VK_FALSE,
    };
    const VkPipelineDepthStencilStateCreateInfo depth_stencil_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .depthTestEnable = dynamic.depth_test_enable,
        .depthWriteEnable = dynamic.depth_write_enable,
        .depthCompareOp = dynamic.depth_test_enable
                              ? MaxwellToVK::ComparisonOp(dynamic.DepthTestFunc())
                              : VK_COMPARE_OP_ALWAYS,
        .depthBoundsTestEnable = dynamic.depth_bounds_enable && device.IsDepthBoundsSupported(),
        .stencilTestEnable = dynamic.stencil_enable,
        .front = GetStencilFaceState(dynamic.front),
        .back = GetStencilFaceState(dynamic.back),
        .minDepthBounds = f32(key.state.depth_bounds_min),
        .maxDepthBounds = f32(key.state.depth_bounds_max),
    };
    if (dynamic.depth_bounds_enable && !device.IsDepthBoundsSupported()) {
        LOG_WARNING(Render_Vulkan, "Depth bounds is enabled but not supported");
    }
    static_vector<VkPipelineColorBlendAttachmentState, Maxwell::NumRenderTargets> cb_attachments;
    const size_t num_attachments{NumAttachments(key.state)};
    for (size_t index = 0; index < num_attachments; ++index) {
        static constexpr std::array mask_table{
            VK_COLOR_COMPONENT_R_BIT,
            VK_COLOR_COMPONENT_G_BIT,
            VK_COLOR_COMPONENT_B_BIT,
            VK_COLOR_COMPONENT_A_BIT,
        };
        const auto& blend{key.state.attachments[index]};
        const std::array mask{blend.Mask()};
        VkColorComponentFlags write_mask{};
        for (size_t i = 0; i < mask_table.size(); ++i) {
            write_mask |= mask[i] ? mask_table[i] : 0;
        }
        write_mask &= ColorOutputMask(index);
        // Blending is never applied to an integer target: Vulkan ignores the state there, and Metal
        // rejects the pipeline outright for it. Mask it off so every driver builds the same state.
        const auto format{VideoCore::Surface::TryPixelFormatFromRenderTargetFormat(
            static_cast<Tegra::RenderTargetFormat>(key.state.color_formats[index]))};
        const bool blend_enabled{blend.enable != 0 &&
                                 !(format && VideoCore::Surface::IsPixelFormatInteger(*format))};
        cb_attachments.push_back({
            .blendEnable = blend_enabled,
            .srcColorBlendFactor = MaxwellToVK::BlendFactor(blend.SourceRGBFactor()),
            .dstColorBlendFactor = MaxwellToVK::BlendFactor(blend.DestRGBFactor()),
            .colorBlendOp = MaxwellToVK::BlendEquation(blend.EquationRGB()),
            .srcAlphaBlendFactor = MaxwellToVK::BlendFactor(blend.SourceAlphaFactor()),
            .dstAlphaBlendFactor = MaxwellToVK::BlendFactor(blend.DestAlphaFactor()),
            .alphaBlendOp = MaxwellToVK::BlendEquation(blend.EquationAlpha()),
            .colorWriteMask = write_mask,
        });
    }
    const VkPipelineColorBlendStateCreateInfo color_blend_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .logicOpEnable = dynamic.logic_op_enable != 0,
        .logicOp = static_cast<VkLogicOp>(dynamic.logic_op.Value()),
        .attachmentCount = static_cast<u32>(cb_attachments.size()),
        .pAttachments = cb_attachments.data(),
        .blendConstants = {}
    };
    static_vector<VkDynamicState, 34> dynamic_states{
        VK_DYNAMIC_STATE_VIEWPORT,           VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_DEPTH_BIAS,         VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_DEPTH_BOUNDS,       VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_LINE_WIDTH,
    };
    if (key.state.extended_dynamic_state) {
        static constexpr std::array extended{
            VK_DYNAMIC_STATE_CULL_MODE_EXT,
            VK_DYNAMIC_STATE_FRONT_FACE_EXT,
            VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
            VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT,
            VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT,
            VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE_EXT,
            VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT,
            VK_DYNAMIC_STATE_STENCIL_OP_EXT,
            VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT,
        };
        dynamic_states.insert(dynamic_states.end(), extended.begin(), extended.end());

        // VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT
        if (!key.state.dynamic_vertex_input) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT);
        }
    }

    // VK_DYNAMIC_STATE_VERTEX_INPUT_EXT
    if (key.state.dynamic_vertex_input) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT);
    }

    // EDS2 - Core (3 states)
    if (key.state.extended_dynamic_state_2) {
        static constexpr std::array extended2{
            VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT,
            VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT,
            VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE_EXT,
        };
        dynamic_states.insert(dynamic_states.end(), extended2.begin(), extended2.end());
    }

    // EDS2 - LogicOp (granular)
    if (key.state.extended_dynamic_state_2_logic_op) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
    }

    // EDS3 - Blending (composite: 3 states)
    if (key.state.extended_dynamic_state_3_blend) {
        static constexpr std::array extended3{
            VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
            VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
            VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        };
        dynamic_states.insert(dynamic_states.end(), extended3.begin(), extended3.end());
    }

    // VK_EXT_color_write_enable fallback for fully on/off render targets when EDS3 blending is not available.
    if (!key.state.extended_dynamic_state_3_blend && key.state.color_write_enable_dynamic) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT);
    }

    // EDS3 - Enables (composite: per-feature)
    if (key.state.extended_dynamic_state_3_enables) {
        if (device.SupportsDynamicState3DepthClampEnable()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT);
        }
        if (device.SupportsDynamicState3LogicOpEnable()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
        }
        if (device.SupportsDynamicState3LineRasterizationMode()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_LINE_RASTERIZATION_MODE_EXT);
        }
        if (device.SupportsDynamicState3ConservativeRasterizationMode()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_CONSERVATIVE_RASTERIZATION_MODE_EXT);
        }
        if (device.SupportsDynamicState3LineStippleEnable()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_LINE_STIPPLE_ENABLE_EXT);
        }
        if (device.SupportsDynamicState3AlphaToCoverageEnable()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT);
        }
        if (device.SupportsDynamicState3AlphaToOneEnable()) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_ALPHA_TO_ONE_ENABLE_EXT);
        }
    }

    const bool is_mesh{IsMeshPipeline()};
    if (is_mesh) {
        // Mesh pipelines have no vertex input or input assembly.
        dynamic_states.erase(std::remove_if(dynamic_states.begin(), dynamic_states.end(),
                                            [](VkDynamicState state) {
                                                return state == VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT ||
                                                       state == VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT ||
                                                       state == VK_DYNAMIC_STATE_VERTEX_INPUT_EXT ||
                                                       state == VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT ||
                                                       state == VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT;
                                            }),
                             dynamic_states.end());
    }
    const VkPipelineDynamicStateCreateInfo dynamic_state_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .dynamicStateCount = static_cast<u32>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT subgroup_size_ci{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT,
        .pNext = nullptr,
        .requiredSubgroupSize = GuestWarpSize,
    };
    static_vector<VkPipelineShaderStageCreateInfo, 5> shader_stages;
    for (size_t stage = 0; stage < Maxwell::MaxShaderStage; ++stage) {
        if (!spv_modules[stage]) {
            continue;
        }
        if (mesh_emulation && mesh_emulation->has_task && stage == mesh_emulation->mesh_stage) {
            continue; // the mesh program runs as a compute shader
        }
        const Shader::Info& info{stage_infos[stage]};
        // Mesh emulation: stage 0 is the vertex shader reading the compute pass's output.
        const bool emulated_vertex{mesh_emulation && stage == 0};
        const VkShaderStageFlagBits stage_flag{
            emulated_vertex
                ? VK_SHADER_STAGE_VERTEX_BIT
                : StageFlag(info, MaxwellToVK::ShaderStage(Shader::StageFromIndex(stage)))};
        // Votes, ballots and shuffles span the guest's 32-thread warp. A driver free to pick a
        // narrower subgroup (Intel runs mesh shaders SIMD16) splits the warp and breaks them.
        const bool uses_warp_ops = info.demoted_conditional_barrier ||
                                   info.orders_warp_shared_memory || info.uses_subgroup_vote ||
                                   info.uses_subgroup_invocation_id ||
                                   info.uses_subgroup_shuffles || info.uses_subgroup_mask;
        const bool force_warp_size = !emulated_vertex && uses_warp_ops && device.IsExtSubgroupSizeControlSupported() &&
                                     device.IsGuestWarpSizeSupported(stage_flag);
        shader_stages.emplace_back(VkPipelineShaderStageCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = force_warp_size ? &subgroup_size_ci : nullptr,
            .flags = 0,
            .stage = stage_flag,
            .module = emulated_vertex ? *mesh_vertex_module : *spv_modules[stage],
            .pName = "main",
            .pSpecializationInfo = nullptr,
        });
    }
    // No pipeline goes to the driver without its vertex (or mesh) stage (#15): the build fails
    // here, with the pipeline's name, and its draws are dropped.
    VkShaderStageFlags stage_mask{};
    for (const VkPipelineShaderStageCreateInfo& stage : shader_stages) {
        stage_mask |= stage.stage;
    }
    if (!HasVertexProcessingStage(stage_mask) || (mesh_emulation && !mesh_vertex_module)) {
        LOG_ERROR(Render_Vulkan,
                  "Graphics pipeline {:016x} has no vertex stage (stages {:#x}, mesh emulation "
                  "{}): not built",
                  key.Hash(), stage_mask, mesh_emulation.has_value());
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    // EDEN_PIPELINE_FAIL_MEMO: what the drop decision line names if this build gives up with
    // memory to spare (#16). The guard above passed, so the vertex stage carries a module; the
    // line records it beside the driver's "vertex stage without a shader" guard.
    last_build_stage_mask = stage_mask;
    last_build_vertex_module = false;
    for (const VkPipelineShaderStageCreateInfo& stage : shader_stages) {
        if ((stage.stage & (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_MESH_BIT_EXT)) != 0 &&
            stage.module != VK_NULL_HANDLE) {
            last_build_vertex_module = true;
        }
    }
    // Mesh emulation draws a plain point, line or triangle list without vertex attributes.
    const VkPipelineVertexInputStateCreateInfo emulation_vertex_input{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .vertexBindingDescriptionCount = 0,
        .pVertexBindingDescriptions = nullptr,
        .vertexAttributeDescriptionCount = 0,
        .pVertexAttributeDescriptions = nullptr,
    };
    const u32 emulation_corners{mesh_emulation ? mesh_emulation->primitive_vertices : 3U};
    const VkPipelineInputAssemblyStateCreateInfo emulation_input_assembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .topology = emulation_corners == 1   ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                    : emulation_corners == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                             : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .primitiveRestartEnable = VK_FALSE,
    };
    VkPipelineCreateFlags flags{};
    if (device.IsKhrPipelineExecutablePropertiesEnabled() && Settings::values.renderer_debug.GetValue()) {
        flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    }
    if (uses_descriptor_buffer) {
        flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }

    const bool unoptimized = (flags & VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT) != 0;
    const auto trace_begin = std::chrono::steady_clock::now();
    TracePipelineBuild("BEGIN", "graphics", key.Hash(), key.unique_hashes, unoptimized);
    const VkGraphicsPipelineCreateInfo pipeline_ci{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = nullptr,
        .flags = flags,
        .stageCount = static_cast<u32>(shader_stages.size()),
        .pStages = shader_stages.data(),
        .pVertexInputState = mesh_emulation ? &emulation_vertex_input
                             : is_mesh      ? nullptr
                                            : &vertex_input_ci,
        .pInputAssemblyState = mesh_emulation ? &emulation_input_assembly
                               : is_mesh      ? nullptr
                                              : &input_assembly_ci,
        .pTessellationState = is_mesh ? nullptr : &tessellation_ci,
        .pViewportState = &viewport_ci,
        .pRasterizationState = &rasterization_ci,
        .pMultisampleState = &multisample_ci,
        .pDepthStencilState = &depth_stencil_ci,
        .pColorBlendState = &color_blend_ci,
        .pDynamicState = &dynamic_state_ci,
        .layout = pipeline_layout,
        .renderPass = render_pass,
        .subpass = 0,
        .basePipelineHandle = nullptr,
        .basePipelineIndex = 0,
    };
    const auto& logical = device.GetLogical();
    if (fragment_workers && !binaries && !is_mesh && !mesh_emulation &&
        key.state.xfb_enabled == 0 &&
        (!rasterization_ci.rasterizerDiscardEnable || key.state.extended_dynamic_state_2) &&
        shader_stages.size() == 2 && shader_stages[0].stage == VK_SHADER_STAGE_VERTEX_BIT &&
        shader_stages[1].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
        try {
            auto linked = BuildFastLinkedGraphicsPipeline(logical, *pipeline_cache, pipeline_ci,
                                                          *fragment_workers);
            linked_libraries = std::move(linked.libraries);
            pipeline = std::move(linked.pipeline);
        } catch (const vk::Exception& exception) {
            if (exception.GetResult() == VK_ERROR_DEVICE_LOST) {
                throw;
            }
            LOG_WARNING(Render_Vulkan,
                        "Fast-linking graphics pipeline {:016x} failed ({}); building it whole",
                        key.Hash(), exception.what());
        }
    }
    if (!pipeline) {
        pipeline = binaries ? binaries->CreateGraphicsPipeline(pipeline_ci, *pipeline_cache,
                                                               GraphicsRecordKey(key))
                            : logical.CreateGraphicsPipeline(pipeline_ci, *pipeline_cache);
    }
    TracePipelineBuild("END", "graphics", key.Hash(), key.unique_hashes, unoptimized,
                       std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - trace_begin)
                           .count());

    // Log graphics pipeline creation
    if (GPU::Logging::IsActive()) {
        const std::string pipeline_info = fmt::format(
            "GraphicsPipeline created: stages={}, attachments={}",
            shader_stages.size(),
            color_blend_ci.attachmentCount
        );
        GPU::Logging::GPULogger::GetInstance().LogPipelineStateChange(pipeline_info);
    }
}

void GraphicsPipeline::Validate() {
    size_t num_images{};
    for (const auto& info : stage_infos) {
        num_images += Shader::NumDescriptors(info.texture_buffer_descriptors);
        num_images += Shader::NumDescriptors(info.image_buffer_descriptors);
        num_images += Shader::NumDescriptors(info.texture_descriptors);
        num_images += Shader::NumDescriptors(info.image_descriptors);
    }
    ASSERT(num_images == num_image_elements);
}

} // namespace Vulkan
