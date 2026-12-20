// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// EDEN_ASTC_BC_LAYER_UPLOAD (issue #173): an ASTC array the runtime transcodes to BC takes the
// layer upload path so each staging request is a group of layers that fits the largest free block,
// not the whole array (88 MiB for Mario Kart World on the base PS5).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "video_core/astc_layer_upload.h"

using VideoCore::AstcBcLayerUploadEnabledFor;
using VideoCore::AstcLayerGroupLayers;
using VideoCore::AstcUploadsByLayer;

namespace {

constexpr std::uint64_t MiB = std::uint64_t{1} << 20;

} // namespace

TEST_CASE("AstcBcLayerUpload: a Switch 2 title defaults it on and the value 0 turns it off",
          "[video_core][host check]") {
    REQUIRE(AstcBcLayerUploadEnabledFor(nullptr, true));
    REQUIRE_FALSE(AstcBcLayerUploadEnabledFor(nullptr, false));
    REQUIRE_FALSE(AstcBcLayerUploadEnabledFor("0", true));
    REQUIRE_FALSE(AstcBcLayerUploadEnabledFor("", true));
    REQUIRE(AstcBcLayerUploadEnabledFor("1", false));
}

TEST_CASE("AstcBcLayerUpload: a BC-transcoded ASTC array takes the layer path only with the switch",
          "[video_core]") {
    // The RGBA8 decode path keeps its own behaviour.
    REQUIRE(AstcUploadsByLayer(true, true, false, false));
    REQUIRE(AstcUploadsByLayer(false, true, true, true) == false);
    // The BC transcode path needs the layer switch on.
    REQUIRE_FALSE(AstcUploadsByLayer(true, false, false, true));
    REQUIRE(AstcUploadsByLayer(true, false, true, true));
    // A BC switch alone does not turn the layer upload on.
    REQUIRE_FALSE(AstcUploadsByLayer(false, false, true, true));
}

TEST_CASE("AstcBcLayerUpload: the 88 MiB array goes in groups that fit the largest free block",
          "[video_core]") {
    // An 88 MiB ASTC array of 88 one-MiB layers: the whole-image request is 88 MiB. Split by the
    // layer path with 8 MiB groups and a 3 MiB largest free block, no group asks over 3 MiB.
    constexpr std::size_t layers = 88;
    constexpr std::uint64_t layer_bytes = MiB;
    constexpr std::uint64_t group_bytes = 8 * MiB;
    constexpr std::uint64_t largest_free = 3 * MiB;
    REQUIRE(layers * layer_bytes > 64 * MiB);
    const std::size_t per_group = AstcLayerGroupLayers(group_bytes, layer_bytes, largest_free);
    REQUIRE(per_group == 3);
    std::size_t groups = 0;
    for (std::size_t first = 0; first < layers; first += per_group) {
        const std::size_t count = (std::min)(per_group, layers - first);
        REQUIRE(count * layer_bytes <= largest_free);
        ++groups;
    }
    REQUIRE(groups == 30);
}
