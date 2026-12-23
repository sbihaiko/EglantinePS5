// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/nx2_present_pacer.h"

TEST_CASE("NX2 display refresh rate follows 120 Hz capability and caps",
          "[video_core][nx2_display_refresh_rate]") {
    using Service::Nx2DisplayRefreshRateHz;
    // The 120 Hz capability gives 120 Hz; without it the display stays at 60 Hz.
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 0, 0, 60) == 120);
    REQUIRE(Nx2DisplayRefreshRateHz(false, false, 0, 0, 60) == 60);
    // An online-locked session keeps 60 Hz.
    REQUIRE(Nx2DisplayRefreshRateHz(true, true, 0, 0, 60) == 60);
    // An FPS limit below 120 caps the display to 60 Hz; 120 and above do not.
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 60, 0, 60) == 60);
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 120, 0, 60) == 120);
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 240, 0, 60) == 120);
    // A host frame rate cap below 120 caps the display to 60 Hz.
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 0, 60, 60) == 60);
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 0, 120, 60) == 120);
    // A configured vsync rate below 120 Hz, other than 60 Hz, caps the display to 60 Hz.
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 0, 0, 30) == 60);
    REQUIRE(Nx2DisplayRefreshRateHz(true, false, 0, 0, 120) == 120);
}
