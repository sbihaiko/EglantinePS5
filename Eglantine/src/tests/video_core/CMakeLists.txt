# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# The video_core tests the release gate runs (LICHII_VIDEO_CORE_TESTS): the render follower, the
# map drain the front waits on, the render flush a deferred submit waits for, the split fence wait,
# the back reload's ring-space handback, the split's front wait, the submit ticks, the submission
# count by call site, the
# acquire drain valve, the per-phase profile line, the typeless storage view keying, the Maxwell
# 32-bit increment and decrement translation, the compute mesh NaN corner drop, the Maxwell GOB
# order of hinted cube arrays, the H.264 Exp-Golomb codes, the armed rasterizer read traps across
# uncache, recache and unmap, the render-lock park a split join reports, the dirty flags an
# unlent clear leaves on the back, the tracker count a batched upload owes for every page it
# untracks, the write-back switches, with the #117 stale-page zero switch (writeback_switches.cpp),
# the texture cache's GOB layout cases (texture_cache_gob_layout.cpp), the covered-download
# selection cases (#141, texture_cache_download_select.cpp), and the pipeline eviction policy with
# the EDEN_PIPELINE_KEEP default (pipeline_eviction_policy.cpp).
# The execution test needs Vulkan, which this build leaves out, so it lives in the full tests
# target. That target stays off in the release build.
#
# nx2_map_consume.cpp exercises the posted map half, which exists only with the two switches
# GpuSplit::MaybeStart reads once at start: EDEN_NX2_RENDER_FOLLOWER=1 (or the render_thread
# setting) and EDEN_NX2_RENDER_OWNS=1. The case skips without them, so the release gate runs the
# "[map_consume]" tag a second time with both set (release.yml), and the gate fails if the case
# fails there.
#
# nx2_render_flush.cpp exercises the flush request a deferred submit waits for (issue #97): with
# EDEN_NX2_RENDER_OWNS the follower holds the scheduler, so GPURender must serve the request with
# EDEN_NX2_PORT_PHASE12 unset too. The case skips without the same two switches, so the release
# gate runs its "[render_flush]" tag with both set as well.

add_executable(video_core_tests
    ampere_fsel_capture.cpp
    ampere_tessellation_refusals.cpp
    direct_entries.cpp
    draw_oom_skip.cpp
    drain_stamp_valve.cpp
    front_skip_same.cpp
    gpu_split.cpp
    gpu_split_payload_guard.cpp
    gpu_split_render_locks.cpp
    eden_profile.cpp
    fermi2d_dst_bytes.cpp
    h264_bit_writer.cpp
    guest_memory_blocks.cpp
    heap_cap.cpp
    astc_bc_layer_upload.cpp
    astc_layer_upload.cpp
    lower_fp16_to_fp32.cpp
    maxwell_atom_inc.cpp
    maxwell_bitfield.cpp
    maxwell_dma_byte_rotate.cpp
    maxwell_dma_identity_remap.cpp
    maxwell_dma_partial_flush.cpp
    maxwell_half_fmz.cpp
    memory_manager_span.cpp
    memory_read_traps.cpp
    memory_tracker_batch.cpp
    mesh_nan_drop.cpp
    native_layout_override.cpp
    nx2_arena_tick.cpp
    nx2_deferred_render.cpp
    nx2_display_refresh_rate.cpp
    nx2_draw_state_stats.cpp
    nx2_front_macro_dispatch.cpp
    nx2_inline_upload.cpp
    nx2_map_consume.cpp
    nx2_note_pools.cpp
    nx2_pack_dirty_word.cpp
    nx2_port_3190.cpp
    nx2_port_3217.cpp
    nx2_port_3231.cpp
    nx2_port_write_serial.cpp
    nx2_render_flags.cpp
    nx2_render_flush.cpp
    nx2_render_follower.cpp
    nx2_split_wait.cpp
    nx2_stages_clean.cpp
    nx2_storage_single_range.cpp
    nx2_switch_read.cpp
    nx2_whole_usage.cpp
    pipeline_eviction_policy.cpp
    ps5_drain_state.cpp
    spirv_image_query_levels.cpp
    spirv_shared_memory_interface.cpp
    split_fence_wait.cpp
    stream_tick_extension.cpp
    submit_sites.cpp
    submit_ticks.cpp
    sw_blit_memory.cpp
    texture_cache_cube_gob_order.cpp
    texture_cache_download_band.cpp
    texture_cache_download_select.cpp
    texture_cache_gob_layout.cpp
    typeless_storage_view.cpp
    unlent_clear_flags.cpp
    writeback_switches.cpp)
target_compile_definitions(video_core_tests PRIVATE
    LICHII_TESTS_LOG_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-log")
target_link_libraries(video_core_tests PRIVATE common core video_core Catch2::Catch2WithMain
    Threads::Threads ${PLATFORM_LIBRARIES})
target_compile_definitions(video_core_tests PRIVATE
    VIDEO_CORE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../video_core")
add_test(NAME video_core_tests COMMAND video_core_tests)
