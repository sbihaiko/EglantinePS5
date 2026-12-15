// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/texture_cache/destroy_pacing.h"

/// EDEN_NX2_PORT_PACED_IMAGE_DESTROY=1: a frame destroys an eighth of the sentenced backlog, at least 256 MiB.
TEST_CASE("Paced image destruction budget is an eighth of the backlog, at least 256 MiB",
          "[video_core][texture_cache]") {
    REQUIRE(VideoCommon::PacedDestroyBudget(0) == u64{256} << 20);
    REQUIRE(VideoCommon::PacedDestroyBudget(u64{1} << 30) == u64{256} << 20);
    REQUIRE(VideoCommon::PacedDestroyBudget(u64{4} << 30) == u64{512} << 20);
}

TEST_CASE("Paced image destruction stops at its budget unless memory is under pressure",
          "[video_core][texture_cache]") {
    const u64 backlog = u64{4} << 30;
    REQUIRE_FALSE(VideoCommon::StopPacedDestroy((u64{512} << 20) - 1, backlog, false));
    REQUIRE(VideoCommon::StopPacedDestroy(u64{512} << 20, backlog, false));
    REQUIRE_FALSE(VideoCommon::StopPacedDestroy(u64{4} << 30, backlog, true));
}
