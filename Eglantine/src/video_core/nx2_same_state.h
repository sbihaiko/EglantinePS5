// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "common/common_types.h"

// EDEN_PS5_SAME_VIEWPORTS=1 and EDEN_PS5_SAME_CONFIGURE=1: skip the per-draw viewport and
// ConfigureImpl work when the state since the last draw did not change in the same recorded
// command buffer state. Both switches are off by default and read once at start.
namespace VideoCommon::SameState {

[[nodiscard]] inline bool ParseSwitch(const char* value) noexcept {
    return value != nullptr && std::strcmp(value, "1") == 0;
}

inline std::atomic<bool> g_same_viewports{ParseSwitch(std::getenv("EDEN_PS5_SAME_VIEWPORTS"))};
inline std::atomic<bool> g_same_configure{ParseSwitch(std::getenv("EDEN_PS5_SAME_CONFIGURE"))};

/// Called by VideoCore::CreateGPU: the frontend sets env.txt after static initialization.
inline void ReadSwitch() {
    g_same_viewports.store(ParseSwitch(std::getenv("EDEN_PS5_SAME_VIEWPORTS")),
                           std::memory_order_relaxed);
    g_same_configure.store(ParseSwitch(std::getenv("EDEN_PS5_SAME_CONFIGURE")),
                           std::memory_order_relaxed);
}

[[nodiscard]] inline bool SameViewports() noexcept {
    return g_same_viewports.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool SameConfigure() noexcept {
    return g_same_configure.load(std::memory_order_relaxed);
}

/// The viewport registers and resolution inputs UpdateViewportsState reads, as raw words for
/// viewport_transform (16 entries, 8 words each).
inline constexpr size_t ViewportTransformWords = 16 * 8;

struct ViewportState {
    const void* scheduler{};
    const void* device{};
    const void* engine{};
    bool scale_offset_enabled{};
    bool uses_rt_fallback{};
    bool rescaling{};
    bool lower_left{};
    bool reduce_z{};
    bool nv_swizzle{};
    bool unrestricted_depth{};
    u32 max_viewports{};
    u32 clip_x{};
    u32 clip_y{};
    u32 clip_width{};
    u32 clip_height{};
    u32 rt_width{};
    u32 rt_height{};
    f32 scale{1.0f};
    f32 jitter_x{};
    f32 jitter_y{};
    std::array<u32, ViewportTransformWords> transforms{};

    bool operator==(const ViewportState&) const = default;
};

/// The inputs and cache serials GraphicsPipeline::ConfigureImpl reads. Every field whose change
/// can change a descriptor, a buffer binding or a binding command belongs here.
struct ConfigureState {
    const void* pipeline{};
    const void* scheduler{};
    const void* engine{};
    const void* memory{};
    bool is_indexed{};
    bool render_pass_active{};
    bool pipeline_bound{};
    bool built{};
    bool rescaling{};
    bool sampled_target{};
    bool has_fragment_barrier{};
    bool render_pass_has_stores{};
    bool memory_changed{};
    u64 changes_landing{};
    u64 tick{};
    u64 render_targets_serial{};
    u64 fast_draw_serial{};
    u64 sync_serial{};
    u64 map_serial{};
    u64 host_pointer_serial{};
    u64 sampling_serial{};
    u64 image_table_changes{};
    u64 sampler_table_changes{};
    u64 image_removal_serial{};
    u64 scale_epoch{};
    u64 vertex_bindings{};
    u64 storage_bindings{};
    u64 texture_bindings{};
    u64 uniform_bindings{};
    u64 buffer_cpu_dirty_serial{};
    u64 buffer_tracked_write_serial{};
    u64 buffer_gpu_dirty_serial{};
    u64 descriptor_payload_hash{};
    u64 descriptor_payload_entries{};
    f32 rescale_up_factor{};
    f32 rescale_down_factor{};
    u32 clip_x{};
    u32 clip_y{};
    u32 clip_width{};
    u32 clip_height{};
    u32 rt0_width{};
    u32 rt0_height{};
    u64 dirty_flags{};
    const void* image_table{};
    const void* sampler_table{};
    u64 tex_header_address{};
    u64 tex_sampler_address{};
    u32 tex_header_limit{};
    u32 tex_sampler_limit{};
    bool via_header_index{};
    f32 fsr_lod_bias{};
    const void* descriptor_payload_address{};
    u64 descriptor_generation{};
    const void* separate_set{};
    u64 const_buffers_hash{};
    u64 texture_frame_tick{};
    bool descriptor_buffer_bound{};
    u32 descriptor_buffer_chunk{};
    bool draw_indirect_active{};
    bool inline_index{};
    bool vertex_repacked{};
    u32 enabled_vertex_buffers{};
    u32 topology{};
    u32 draw_mode{};
    bool draw_indexed{};
    u32 draw_element_count{};
    u32 base_index{};
    u32 base_instance{};
    u32 instance_count{};
    u32 drawn_instances{};
    u32 vertex_buffer_first{};
    u32 vertex_buffer_count{};
    u64 index_buffer_start{};
    u64 index_buffer_end{};
    u32 index_format{};
    u32 index_buffer_first{};
    u32 index_buffer_count{};
    u64 vertex_streams_hash{};
    u64 buffer_frame_tick{};
    u64 buffer_deletions{};
    u64 vertex_buffers_serial{};
    const void* buffer_channel{};

    bool operator==(const ConfigureState&) const = default;
};

/// Remembers the last recorded state for one recorded command buffer and render pass.
template <typename State>
class Gate {
public:
    [[nodiscard]] bool Valid() const noexcept {
        return valid;
    }

    [[nodiscard]] bool Matches(const State& state, u64 epoch, u64 render_pass) const noexcept {
        return valid && epoch == last_epoch && render_pass == last_render_pass &&
               state == last_state;
    }

    void Record(const State& state, u64 epoch, u64 render_pass) noexcept {
        last_state = state;
        last_epoch = epoch;
        last_render_pass = render_pass;
        valid = true;
    }

    void Reset() noexcept {
        valid = false;
    }

private:
    State last_state{};
    u64 last_epoch{};
    u64 last_render_pass{};
    bool valid{};
};

enum class GateStep : u8 {
    Off,
    Skip,
    Record,
};

/// Off resets the gate, Skip means the same state repeats, Record stores the new state.
template <typename State>
[[nodiscard]] GateStep StepGate(Gate<State>& gate, bool enabled, const State& state, u64 epoch,
                                u64 render_pass) noexcept {
    if (!enabled) {
        gate.Reset();
        return GateStep::Off;
    }
    if (gate.Matches(state, epoch, render_pass)) {
        return GateStep::Skip;
    }
    gate.Record(state, epoch, render_pass);
    return GateStep::Record;
}

/// The configure gate applies to a call that is not deferred and whose draw state can be reused.
[[nodiscard]] inline bool ConfigureGateApplies(bool same_configure, bool deferred,
                                               bool can_reuse_draw_state) noexcept {
    return same_configure && !deferred && can_reuse_draw_state;
}

/// Hands the separate set to a binding. A kept set stays on the pipeline for the gate skip.
template <typename Set>
[[nodiscard]] Set HandOffSeparateSet(Set& current, bool keep) {
    if (keep) {
        return current;
    }
    return std::move(current);
}

} // namespace VideoCommon::SameState
