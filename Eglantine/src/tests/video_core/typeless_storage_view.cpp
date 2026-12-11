// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <optional>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/shader_info.h"
#include "video_core/renderer_vulkan/typeless_storage_view.h"

namespace {

// Stands in for a VkImageView: it keeps the texture type it was made for.
struct FakeView {
    Shader::TextureType texture_type;
};

using Views = std::array<std::optional<FakeView>, Shader::NUM_TEXTURE_TYPES>;

} // namespace

TEST_CASE("Alternating 2D and 2D-array storage accesses read back each layer's own view",
          "[video_core][typeless_storage]") {
    Views views{};
    int created{};
    const auto make = [&](Shader::TextureType texture_type) {
        ++created;
        return FakeView{texture_type};
    };
    for (int access = 0; access < 4; ++access) {
        const Shader::TextureType texture_type{access % 2 == 0
                                                   ? Shader::TextureType::Color2D
                                                   : Shader::TextureType::ColorArray2D};
        const FakeView& view{*Vulkan::TypelessStorageView(views, true, texture_type, make)};
        REQUIRE(view.texture_type == texture_type);
    }
    REQUIRE(created == 2);
}

TEST_CASE("Without the switch, every typeless storage access shares the first view",
          "[video_core][typeless_storage]") {
    Views views{};
    const auto make = [](Shader::TextureType texture_type) { return FakeView{texture_type}; };
    const FakeView& first{
        *Vulkan::TypelessStorageView(views, false, Shader::TextureType::Color2D, make)};
    const FakeView& second{
        *Vulkan::TypelessStorageView(views, false, Shader::TextureType::ColorArray2D, make)};
    REQUIRE(first.texture_type == Shader::TextureType::Color2D);
    REQUIRE(second.texture_type == Shader::TextureType::Color2D);
}
