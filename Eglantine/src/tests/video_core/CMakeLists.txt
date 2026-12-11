# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# The video_core tests the release gate runs (LICHII_VIDEO_CORE_TESTS): the render follower, the
# split fence wait, the submit ticks and the acquire drain valve. The full tests target stays off
# in the release build.
add_executable(video_core_tests
    nx2_render_follower.cpp
    drain_stamp_valve.cpp
    split_fence_wait.cpp
    submit_ticks.cpp)
target_link_libraries(video_core_tests PRIVATE common core video_core Catch2::Catch2WithMain
    Threads::Threads ${PLATFORM_LIBRARIES})
add_test(NAME video_core_tests COMMAND video_core_tests)
