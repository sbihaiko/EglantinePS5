// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// EDEN_ASTC_LAYER_UPLOAD_MIB (issue #173): the launch default of the layer upload for Switch 2
// titles, and the split of a layered upload into groups that fit the pool's largest free block.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "video_core/astc_layer_upload.h"

using VideoCore::AstcLayerGroupLayers;
using VideoCore::AstcLayerUploadBytesFor;

namespace {

constexpr std::uint64_t MiB = std::uint64_t{1} << 20;

std::vector<std::size_t> SplitLayers(std::size_t layers, std::uint64_t layer_bytes,
                                     std::uint64_t group_bytes, std::uint64_t largest_free) {
    std::vector<std::size_t> groups;
    for (std::size_t first = 0; first < layers;) {
        const std::size_t count = AstcLayerGroupLayers(group_bytes, layer_bytes, largest_free);
        const std::size_t take = count < layers - first ? count : layers - first;
        groups.push_back(take);
        first += take;
    }
    return groups;
}

} // namespace

TEST_CASE("AstcLayerUpload: a Switch 2 title defaults to 8 MiB groups", "[video_core][host check]") {
    REQUIRE(AstcLayerUploadBytesFor(nullptr, true) == 8 * MiB);
    REQUIRE(AstcLayerUploadBytesFor(nullptr, false) == 0);
}

TEST_CASE("AstcLayerUpload: an explicit value overrides the Switch 2 default", "[video_core][host check]") {
    REQUIRE(AstcLayerUploadBytesFor("0", true) == 0);
    REQUIRE(AstcLayerUploadBytesFor("4", true) == 4 * MiB);
    REQUIRE(AstcLayerUploadBytesFor("4", false) == 4 * MiB);
    REQUIRE(AstcLayerUploadBytesFor("64", true) == 32 * MiB);
}

TEST_CASE("AstcLayerUpload: a layered upload larger than the free block splits into fitting groups",
          "[video_core]") {
    const std::vector<std::size_t> groups = SplitLayers(10, MiB, 8 * MiB, 3 * MiB);
    REQUIRE(groups == std::vector<std::size_t>{3, 3, 3, 1});
    for (const std::size_t count : groups) {
        REQUIRE(count * MiB <= 3 * MiB);
    }
}

TEST_CASE("AstcLayerUpload: a group is one layer when a layer is larger than the free block",
          "[video_core]") {
    REQUIRE(SplitLayers(3, 4 * MiB, 8 * MiB, 2 * MiB) == std::vector<std::size_t>{1, 1, 1});
}

TEST_CASE("AstcLayerUpload: an unknown free block leaves the group unchanged", "[video_core]") {
    REQUIRE(SplitLayers(10, MiB, 8 * MiB, 0) == std::vector<std::size_t>{8, 2});
}
