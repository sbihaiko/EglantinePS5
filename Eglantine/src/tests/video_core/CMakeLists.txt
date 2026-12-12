# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# The video_core tests the release gate runs (LICHII_VIDEO_CORE_TESTS): the render follower, the
# map drain the front waits on, the split fence wait, the split's front wait, the submit ticks, the
# acquire drain valve, the per-phase profile line, the typeless storage view keying, the Maxwell
# 32-bit increment and decrement translation, the compute mesh NaN corner drop, the Maxwell GOB
# order of hinted cube arrays, the H.264 Exp-Golomb codes, the armed rasterizer read traps across
# uncache, recache and unmap, the render-lock park a split join reports, and the dirty flags an
# unlent clear leaves on the back.
# The execution test needs Vulkan, which this build leaves out, so it lives in the full tests
# target. That target stays off in the release build.
add_executable(video_core_tests
    ampere_fsel_capture.cpp
    ampere_tessellation_refusals.cpp
    drain_stamp_valve.cpp
    gpu_split_payload_guard.cpp
    gpu_split_render_locks.cpp
    eden_profile.cpp
    h264_bit_writer.cpp
    heap_cap.cpp
    lower_fp16_to_fp32.cpp
    maxwell_atom_inc.cpp
    maxwell_bitfield.cpp
    maxwell_half_fmz.cpp
    memory_read_traps.cpp
    mesh_nan_drop.cpp
    native_layout_override.cpp
    nx2_map_consume.cpp
    nx2_render_follower.cpp
    nx2_split_wait.cpp
    spirv_image_query_levels.cpp
    spirv_shared_memory_interface.cpp
    split_fence_wait.cpp
    submit_ticks.cpp
    texture_cache_cube_gob_order.cpp
    typeless_storage_view.cpp
    unlent_clear_flags.cpp)
target_link_libraries(video_core_tests PRIVATE common core video_core Catch2::Catch2WithMain
    Threads::Threads ${PLATFORM_LIBRARIES})
add_test(NAME video_core_tests COMMAND video_core_tests)
