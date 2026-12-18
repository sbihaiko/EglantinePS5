// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #179: EDEN_PS5_DRAIN_STATS counts GpuSplit drains by DrainSite and the per-draw cost of
// UpdateViewportsState and GraphicsPipeline::ConfigureImpl; EDEN_PS5_SAME_VIEWPORTS and
// EDEN_PS5_SAME_CONFIGURE skip the work when the state did not change since the last draw.

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2_clear_fixes.h"
#include "video_core/nx2_drain_stats.h"
#include "video_core/nx2_same_state.h"

namespace {

using namespace VideoCommon::DrainStats;
using namespace VideoCommon::SameState;

ViewportState ViewportKey() {
    ViewportState state;
    state.scheduler = reinterpret_cast<const void*>(0xb000);
    state.device = reinterpret_cast<const void*>(0xc000);
    state.engine = reinterpret_cast<const void*>(0xd000);
    state.scale_offset_enabled = true;
    state.uses_rt_fallback = false;
    state.rescaling = true;
    state.lower_left = true;
    state.reduce_z = true;
    state.nv_swizzle = true;
    state.unrestricted_depth = true;
    state.max_viewports = 16;
    state.clip_x = 10;
    state.clip_y = 20;
    state.clip_width = 1920;
    state.clip_height = 1080;
    state.rt_width = 1920;
    state.rt_height = 1080;
    state.scale = 2.0f;
    state.jitter_x = 0.5f;
    state.jitter_y = -0.5f;
    state.transforms.fill(0);
    state.transforms[0] = 0x12345678;
    state.transforms[127] = 0x9abcdef0;
    return state;
}

ConfigureState ConfigureKey() {
    ConfigureState state;
    state.pipeline = reinterpret_cast<const void*>(0x1000);
    state.scheduler = reinterpret_cast<const void*>(0xf000);
    state.engine = reinterpret_cast<const void*>(0x2000);
    state.memory = reinterpret_cast<const void*>(0x3000);
    state.memory_changed = false;
    state.changes_landing = 0;
    state.is_indexed = true;
    state.render_pass_active = true;
    state.pipeline_bound = true;
    state.built = true;
    state.rescaling = true;
    state.sampled_target = false;
    state.has_fragment_barrier = false;
    state.render_pass_has_stores = false;
    state.tick = 7;
    state.render_targets_serial = 8;
    state.fast_draw_serial = 9;
    state.sync_serial = 10;
    state.map_serial = 11;
    state.host_pointer_serial = 12;
    state.sampling_serial = 13;
    state.image_table_changes = 14;
    state.sampler_table_changes = 15;
    state.image_removal_serial = 16;
    state.scale_epoch = 17;
    state.vertex_bindings = 18;
    state.storage_bindings = 19;
    state.texture_bindings = 20;
    state.uniform_bindings = 21;
    state.buffer_cpu_dirty_serial = 22;
    state.buffer_tracked_write_serial = 23;
    state.buffer_gpu_dirty_serial = 24;
    state.descriptor_payload_hash = 25;
    state.descriptor_payload_entries = 26;
    state.rescale_up_factor = 2.0f;
    state.rescale_down_factor = 0.5f;
    state.clip_x = 30;
    state.clip_y = 40;
    state.clip_width = 1920;
    state.clip_height = 1080;
    state.rt0_width = 1920;
    state.rt0_height = 1080;
    state.dirty_flags = 0;
    state.image_table = reinterpret_cast<const void*>(0x5000);
    state.sampler_table = reinterpret_cast<const void*>(0x6000);
    state.tex_header_address = 0x7000;
    state.tex_sampler_address = 0x8000;
    state.tex_header_limit = 64;
    state.tex_sampler_limit = 64;
    state.via_header_index = true;
    state.fsr_lod_bias = 0.0f;
    state.descriptor_payload_address = reinterpret_cast<const void*>(0x9000);
    state.descriptor_generation = 27;
    state.separate_set = reinterpret_cast<const void*>(0xa000);
    state.const_buffers_hash = 28;
    state.texture_frame_tick = 29;
    state.descriptor_buffer_bound = true;
    state.descriptor_buffer_chunk = 7;
    state.draw_indirect_active = false;
    state.inline_index = false;
    state.vertex_repacked = false;
    state.enabled_vertex_buffers = 3;
    state.topology = 4;
    state.draw_mode = 1;
    state.draw_indexed = true;
    state.draw_element_count = 36;
    state.base_index = 5;
    state.base_instance = 6;
    state.instance_count = 1;
    state.drawn_instances = 0;
    state.vertex_buffer_first = 2;
    state.vertex_buffer_count = 4;
    state.index_buffer_start = 0x10000;
    state.index_buffer_end = 0x20000;
    state.index_format = 2;
    state.index_buffer_first = 8;
    state.index_buffer_count = 12;
    state.vertex_streams_hash = 30;
    state.buffer_frame_tick = 31;
    state.buffer_deletions = 32;
    state.vertex_buffers_serial = 33;
    state.buffer_channel = reinterpret_cast<const void*>(0xe000);
    return state;
}

} // Anonymous namespace

TEST_CASE("DrainStats switch reads only the value 1", "[video_core][ps5_drain_state]") {
    CHECK_FALSE(VideoCommon::DrainStats::ParseSwitch(nullptr));
    CHECK_FALSE(VideoCommon::DrainStats::ParseSwitch(""));
    CHECK_FALSE(VideoCommon::DrainStats::ParseSwitch("0"));
    CHECK_FALSE(VideoCommon::DrainStats::ParseSwitch("true"));
    CHECK(VideoCommon::DrainStats::ParseSwitch("1"));
}

TEST_CASE("DrainStats: a window holds the per-site waits and the per-draw costs",
          "[video_core][ps5_drain_state]") {
    Counters counters;
    counters.AddWait(2, 1'500'000);
    counters.AddWait(2, 500'000);
    counters.AddWait(0, 250'000);
    counters.AddViewport(600, false);
    counters.AddViewport(500, true);
    counters.AddViewport(400, false);
    counters.AddConfigure(2'000, false);

    Window window = counters.Take();
    window.seconds = 1.0;
    REQUIRE(window.waits[2] == 2);
    REQUIRE(window.wait_ns[2] == 2'000'000);
    REQUIRE(window.waits[0] == 1);
    REQUIRE(window.wait_ns[0] == 250'000);
    REQUIRE(window.waits[1] == 0);
    REQUIRE(window.viewport_calls == 3);
    REQUIRE(window.viewport_skipped == 1);
    REQUIRE(window.viewport_work_ns == 1'000);
    REQUIRE(window.configure_calls == 1);
    REQUIRE(window.configure_skipped == 0);
    REQUIRE(window.configure_work_ns == 2'000);

    // Take clears the counters.
    const Window empty = counters.Take();
    REQUIRE(empty.waits[2] == 0);
    REQUIRE(empty.wait_ns[2] == 0);
    REQUIRE(empty.viewport_calls == 0);
    REQUIRE(empty.viewport_skipped == 0);
    REQUIRE(empty.viewport_work_ns == 0);
    REQUIRE(empty.configure_calls == 0);
    REQUIRE(empty.configure_work_ns == 0);

    const std::string line = FormatWindow(window);
    CHECK(line.find("GpuSplit drains in 1.00 s by site:") == 0);
    CHECK(line.find("other=1/0.250ms") != std::string::npos);
    CHECK(line.find("acquire=2/2.000ms") != std::string::npos);
    CHECK(line.find("viewports calls=3 skipped=1 work_us=0.50") != std::string::npos);
    CHECK(line.find("configure calls=1 skipped=0 work_us=2.00") != std::string::npos);
}

TEST_CASE("DrainStats cost timer counts work and skip paths only when enabled",
          "[video_core][ps5_drain_state]") {
    const bool previous = g_enabled.load();
    g_counters.Take();
    g_enabled.store(true, std::memory_order_relaxed);
    {
        CostTimer viewport{CostKind::Viewports};
        viewport.Skip();
    }
    {
        CostTimer configure{CostKind::Configure};
        volatile u64 sink = 0;
        for (u64 i = 0; i < 10'000; ++i) {
            sink = sink + i;
        }
    }
    const Window window = g_counters.Take();
    g_enabled.store(previous, std::memory_order_relaxed);
    REQUIRE(window.viewport_calls == 1);
    REQUIRE(window.viewport_skipped == 1);
    REQUIRE(window.viewport_work_ns == 0);
    REQUIRE(window.configure_calls == 1);
    REQUIRE(window.configure_skipped == 0);
    REQUIRE(window.configure_work_ns > 0);
}

TEST_CASE("SameState switches are off unless set to 1", "[video_core][ps5_drain_state]") {
    CHECK_FALSE(VideoCommon::SameState::ParseSwitch(nullptr));
    CHECK_FALSE(VideoCommon::SameState::ParseSwitch(""));
    CHECK_FALSE(VideoCommon::SameState::ParseSwitch("0"));
    CHECK_FALSE(VideoCommon::SameState::ParseSwitch("yes"));
    CHECK(VideoCommon::SameState::ParseSwitch("1"));
}

TEST_CASE("ClearFixes is on unless set to 0 and is read again per core",
          "[video_core][ps5_drain_state]") {
    using VideoCommon::ClearFixes::Enabled;
    using VideoCommon::ClearFixes::ReadSwitch;
    const char* const previous = std::getenv("EDEN_NX2_CLEAR_FIXES");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_CLEAR_FIXES", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_CLEAR_FIXES");
        }
        ReadSwitch();
    };

    unsetenv("EDEN_NX2_CLEAR_FIXES");
    ReadSwitch();
    REQUIRE(Enabled());

    // A game's switch file is applied after static initialization: the next ReadSwitch sees it.
    setenv("EDEN_NX2_CLEAR_FIXES", "0", 1);
    REQUIRE(Enabled());
    ReadSwitch();
    REQUIRE_FALSE(Enabled());

    setenv("EDEN_NX2_CLEAR_FIXES", "1", 1);
    ReadSwitch();
    REQUIRE(Enabled());
}

TEST_CASE("CountedWait plan times a wait and feeds each stat by its own switch",
          "[video_core][ps5_drain_state]") {
    const WaitPlan neither = PlanWait(false, false);
    CHECK_FALSE(neither.time);
    CHECK_FALSE(neither.acquire);
    CHECK_FALSE(neither.drain);

    const WaitPlan acquire = PlanWait(true, false);
    CHECK(acquire.time);
    CHECK(acquire.acquire);
    CHECK_FALSE(acquire.drain);

    const WaitPlan drain = PlanWait(false, true);
    CHECK(drain.time);
    CHECK_FALSE(drain.acquire);
    CHECK(drain.drain);

    const WaitPlan both = PlanWait(true, true);
    CHECK(both.time);
    CHECK(both.acquire);
    CHECK(both.drain);
}

TEST_CASE("SameState gate step is off with the switch, skips a repeat, and records a change",
          "[video_core][ps5_drain_state]") {
    Gate<ViewportState> gate;
    const ViewportState first = ViewportKey();
    CHECK(StepGate(gate, false, first, 1, 1) == GateStep::Off);
    CHECK_FALSE(gate.Valid());
    CHECK(StepGate(gate, true, first, 1, 1) == GateStep::Record);
    CHECK(StepGate(gate, true, first, 1, 1) == GateStep::Skip);
    CHECK(StepGate(gate, true, first, 2, 1) == GateStep::Record);

    ViewportState changed = first;
    changed.clip_x = 11;
    CHECK(StepGate(gate, true, changed, 2, 1) == GateStep::Record);
    CHECK(StepGate(gate, true, changed, 2, 1) == GateStep::Skip);
    CHECK(StepGate(gate, false, changed, 2, 1) == GateStep::Off);
    CHECK(StepGate(gate, true, changed, 2, 1) == GateStep::Record);
}

TEST_CASE("SameState configure gate applies only to a non-deferred call with the gate on",
          "[video_core][ps5_drain_state]") {
    CHECK(ConfigureGateApplies(true, false, true));
    CHECK_FALSE(ConfigureGateApplies(false, false, true));
    CHECK_FALSE(ConfigureGateApplies(true, true, true));
    CHECK_FALSE(ConfigureGateApplies(true, false, false));
}

TEST_CASE("SameState separate set is copied only when the configure gate applies",
          "[video_core][ps5_drain_state]") {
    std::shared_ptr<int> pipeline_set = std::make_shared<int>(7);
    const std::shared_ptr<int> kept = HandOffSeparateSet(pipeline_set, true);
    CHECK(pipeline_set != nullptr);
    CHECK(kept == pipeline_set);
    CHECK(pipeline_set.use_count() == 2);

    std::shared_ptr<int> other = std::make_shared<int>(9);
    const std::shared_ptr<int> handed = HandOffSeparateSet(
        other, ConfigureGateApplies(false, false, true));
    CHECK(other == nullptr);
    CHECK(handed != nullptr);
    CHECK(handed.use_count() == 1);
}

TEST_CASE("SameState viewport gate skips only the same state in the same recorded pass",
          "[video_core][ps5_drain_state]") {
    Gate<ViewportState> gate;
    const ViewportState state = ViewportKey();
    CHECK_FALSE(gate.Matches(state, 10, 3));
    gate.Record(state, 10, 3);
    CHECK(gate.Matches(state, 10, 3));
    CHECK_FALSE(gate.Matches(state, 11, 3));
    CHECK_FALSE(gate.Matches(state, 10, 4));
    ViewportState changed = state;
    changed.transforms[127] ^= 1;
    CHECK_FALSE(gate.Matches(changed, 10, 3));
    gate.Reset();
    CHECK_FALSE(gate.Matches(state, 10, 3));

    const auto differs = [&state](ViewportState other) {
        return !(other == state);
    };
    {
        ViewportState other = state;
        other.scheduler = reinterpret_cast<const void*>(0xb001);
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.device = reinterpret_cast<const void*>(0xc001);
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.engine = reinterpret_cast<const void*>(0xd001);
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.scale_offset_enabled = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.uses_rt_fallback = true;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.rescaling = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.lower_left = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.reduce_z = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.nv_swizzle = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.unrestricted_depth = false;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.max_viewports = 8;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.clip_x += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.clip_y += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.clip_width += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.clip_height += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.rt_width += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.rt_height += 1;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.scale = 1.0f;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.jitter_x += 1.0f;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.jitter_y += 1.0f;
        CHECK(differs(other));
    }
    {
        ViewportState other = state;
        other.transforms[0] ^= 1;
        CHECK(differs(other));
    }
}

TEST_CASE("SameState configure gate skips only the same inputs in the same recorded pass",
          "[video_core][ps5_drain_state]") {
    Gate<ConfigureState> gate;
    const ConfigureState state = ConfigureKey();
    CHECK_FALSE(gate.Matches(state, 20, 5));
    gate.Record(state, 20, 5);
    CHECK(gate.Matches(state, 20, 5));
    CHECK_FALSE(gate.Matches(state, 21, 5));
    CHECK_FALSE(gate.Matches(state, 20, 6));
    gate.Reset();
    CHECK_FALSE(gate.Matches(state, 20, 5));

    const auto differs = [&state](ConfigureState other) { return !(other == state); };
    {
        ConfigureState other = state;
        other.pipeline = reinterpret_cast<const void*>(0x1001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.scheduler = reinterpret_cast<const void*>(0xf001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.engine = reinterpret_cast<const void*>(0x2001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.memory = reinterpret_cast<const void*>(0x3001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.memory_changed = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.changes_landing += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.is_indexed = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.render_pass_active = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.pipeline_bound = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.built = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.rescaling = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.sampled_target = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.has_fragment_barrier = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.render_pass_has_stores = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.tick += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.render_targets_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.fast_draw_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.sync_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.map_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.host_pointer_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.sampling_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.image_table_changes += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.sampler_table_changes += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.image_removal_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.scale_epoch += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_bindings += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.storage_bindings += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.texture_bindings += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.uniform_bindings += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_cpu_dirty_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_tracked_write_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_gpu_dirty_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_payload_hash += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_payload_entries += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.rescale_up_factor = 1.0f;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.rescale_down_factor = 1.0f;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.clip_x += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.clip_y += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.clip_width += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.clip_height += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.rt0_width += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.rt0_height += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.dirty_flags ^= 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.image_table = reinterpret_cast<const void*>(0x5001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.sampler_table = reinterpret_cast<const void*>(0x6001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.tex_header_address += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.tex_sampler_address += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.tex_header_limit += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.tex_sampler_limit += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.via_header_index = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.fsr_lod_bias = 1.0f;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_payload_address = reinterpret_cast<const void*>(0x9001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_generation += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.separate_set = reinterpret_cast<const void*>(0xa001);
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.const_buffers_hash += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.texture_frame_tick += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_buffer_bound = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.descriptor_buffer_chunk += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.draw_indirect_active = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.inline_index = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_repacked = true;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.enabled_vertex_buffers += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.topology += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.draw_mode += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.draw_indexed = false;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.draw_element_count += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.base_index += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.base_instance += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.instance_count += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.drawn_instances += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_buffer_first += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_buffer_count += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.index_buffer_start += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.index_buffer_end += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.index_format += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.index_buffer_first += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.index_buffer_count += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_streams_hash += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_frame_tick += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_deletions += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.vertex_buffers_serial += 1;
        CHECK(differs(other));
    }
    {
        ConfigureState other = state;
        other.buffer_channel = reinterpret_cast<const void*>(0xe001);
        CHECK(differs(other));
    }
}
