// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_port_switches.h"
#include "video_core/surface.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/textures/texture.h"

namespace {

using Tegra::Texture::ComponentType;
using Tegra::Texture::TextureFormat;
using Tegra::Texture::TextureType;
using Tegra::Texture::TICEntry;
using Tegra::Texture::TICHeaderVersion;
using VideoCore::Surface::PixelFormat;

TICEntry MakeTic(TextureFormat format, ComponentType type, TextureType texture_type, u32 hint) {
    TICEntry tic{};
    tic.address_low = 0x100000;
    tic.format.Assign(format);
    tic.r_type.Assign(type);
    tic.g_type.Assign(type);
    tic.b_type.Assign(type);
    tic.a_type.Assign(type);
    tic.texture_type.Assign(texture_type);
    tic.header_version.Assign(TICHeaderVersion::BlockLinear);
    tic.load_store_hint.Assign(hint);
    tic.width_minus_one.Assign(63);
    tic.height_minus_1.Assign(63);
    tic.depth_minus_1.Assign(0);
    return tic;
}

/// EDEN_NX2_PORT_CUBE_GOB is off by default: the new order belongs to the switch alone.
struct CubeGobScope {
    CubeGobScope() {
        VideoCore::PortSwitches::g_cube_gob.store(true, std::memory_order_relaxed);
    }
    ~CubeGobScope() {
        VideoCore::PortSwitches::g_cube_gob.store(false, std::memory_order_relaxed);
    }
};

} // namespace

TEST_CASE("The cube-array GOB order is off by default", "[video_core][texture_cache][gob_layout]") {
    REQUIRE_FALSE(VideoCore::PortSwitches::CubeGob());
    CHECK_FALSE(VideoCommon::ImageInfo{
        MakeTic(TextureFormat::BC6H_U16, ComponentType::FLOAT, TextureType::TextureCubeArray, 1)}
                    .maxwell_gob_layout);
}

TEST_CASE("A hinted cube array takes the Maxwell GOB order",
          "[video_core][texture_cache][gob_layout]") {
    SECTION("A hinted BC6H cube array keeps the Maxwell order") {
        CubeGobScope on;
        const auto tic = MakeTic(TextureFormat::BC6H_U16, ComponentType::FLOAT,
                                 TextureType::TextureCubeArray, 1);
        const VideoCommon::ImageInfo info{tic};
        CHECK(info.format == PixelFormat::BC6H_UFLOAT);
        CHECK(info.type == VideoCommon::ImageType::e2D);
        CHECK(info.resources.layers == 6);
        CHECK(info.maxwell_gob_layout);
        // The upload gate also selects the Maxwell order for this block-compressed array.
        CHECK(VideoCommon::IsMaxwellGobUpload(info, tic));
    }

    SECTION("A hinted RGBA8 cube array keeps the Maxwell order") {
        CubeGobScope on;
        const auto tic = MakeTic(TextureFormat::A8B8G8R8, ComponentType::UNORM,
                                 TextureType::TextureCubeArray, 1);
        const VideoCommon::ImageInfo info{tic};
        CHECK(info.format == PixelFormat::A8B8G8R8_UNORM);
        CHECK(info.maxwell_gob_layout);
        // The upload gate keeps its own format list: RGBA8 is not one of its uploads.
        CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(info, tic));
    }

    SECTION("A hinted R8 cube array keeps the Maxwell order") {
        CubeGobScope on;
        const auto tic =
            MakeTic(TextureFormat::R8, ComponentType::UNORM, TextureType::TextureCubeArray, 1);
        const VideoCommon::ImageInfo info{tic};
        CHECK(info.maxwell_gob_layout);
        CHECK(VideoCommon::IsMaxwellGobUpload(info, tic));
    }

    SECTION("A hinted BC7 cube array keeps the BC7 rule on the upload gate") {
        CubeGobScope on;
        const auto tic =
            MakeTic(TextureFormat::BC7U, ComponentType::UNORM, TextureType::TextureCubeArray, 1);
        const VideoCommon::ImageInfo info{tic};
        CHECK(info.format == PixelFormat::BC7_UNORM);
        CHECK(info.maxwell_gob_layout);
        // IsMaxwellGobUpload skips BC7, so the BC7 branch wins over the cube-array branch.
        CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(info, tic));
    }

    SECTION("Only a cube array takes the new order") {
        CubeGobScope on;
        for (const auto texture_type :
             {TextureType::Texture1D, TextureType::Texture1DArray, TextureType::Texture2D,
              TextureType::Texture2DArray, TextureType::TextureCubemap, TextureType::Texture3D}) {
            CHECK_FALSE(VideoCommon::ImageInfo{
                MakeTic(TextureFormat::BC6H_U16, ComponentType::FLOAT, texture_type, 1)}
                            .maxwell_gob_layout);
        }
        // The BC7 rule of the base keeps its own shape: every non-3D type sets the flag.
        CHECK(VideoCommon::ImageInfo{
            MakeTic(TextureFormat::BC7U, ComponentType::UNORM, TextureType::Texture2D, 1)}
                  .maxwell_gob_layout);
        CHECK_FALSE(VideoCommon::ImageInfo{
            MakeTic(TextureFormat::BC7U, ComponentType::UNORM, TextureType::Texture3D, 1)}
                        .maxwell_gob_layout);
    }

    SECTION("A hinted cube array without the hint keeps the native order") {
        CubeGobScope on;
        CHECK_FALSE(VideoCommon::ImageInfo{MakeTic(TextureFormat::BC6H_U16, ComponentType::FLOAT,
                                                   TextureType::TextureCubeArray, 0)}
                        .maxwell_gob_layout);
    }
}
