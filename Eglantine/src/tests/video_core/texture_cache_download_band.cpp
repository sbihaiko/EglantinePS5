// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <span>
#include <vector>

#include "video_core/texture_cache/types.h"
#include "video_core/texture_cache/util.h"
#include "video_core/textures/decoders.h"

namespace {

using VideoCommon::ImageInfo;
using VideoCommon::ImageType;
using VideoCommon::MakeDownloadBand;
using VideoCommon::SwizzleDownloadBand;
using VideoCore::Surface::PixelFormat;

constexpr DAddr ImageAddr = 0x8000'0000;

ImageInfo LinearInfo(u32 width, u32 height, u32 pitch) {
    ImageInfo info{};
    info.type = ImageType::Linear;
    info.format = PixelFormat::A8B8G8R8_UNORM;
    info.size = {width, height, 1};
    info.pitch = pitch;
    info.resources = {.levels = 1, .layers = 1};
    return info;
}

ImageInfo TiledInfo(u32 width, u32 height) {
    ImageInfo info{};
    info.type = ImageType::e2D;
    info.format = PixelFormat::A8B8G8R8_UNORM;
    info.size = {width, height, 1};
    info.resources = {.levels = 1, .layers = 1};
    return info;
}

TEST_CASE("A read of pitch-linear rows downloads only those rows",
          "[video_core][texture_cache][download_band]") {
    // Rows of 256 bytes. The read covers bytes [512, 1024): rows 2 and 3.
    const ImageInfo info = LinearInfo(64, 8, 256);
    const auto band = MakeDownloadBand(info, ImageAddr, ImageAddr + 512, ImageAddr + 1024);
    REQUIRE(band.has_value());
    CHECK(band->copy.image_offset.y == 2);
    CHECK(band->copy.image_extent.height == 2);
    CHECK(band->copy.buffer_size == 512);
    CHECK(band->guest_begin == ImageAddr + 512);
    CHECK(band->guest_end == ImageAddr + 1024);
}

TEST_CASE("A read of block-linear rows downloads whole GOB row groups",
          "[video_core][texture_cache][download_band]") {
    // Rows of 256 bytes and a block height of one GOB: a group of 8 rows is 2048 bytes.
    const ImageInfo info = TiledInfo(64, 64);
    const auto band = MakeDownloadBand(info, ImageAddr, ImageAddr + 2048, ImageAddr + 2052);
    REQUIRE(band.has_value());
    CHECK(band->copy.image_offset.y == 8);
    CHECK(band->copy.image_extent.height == 8);
    CHECK(band->copy.buffer_size == 2048);
    CHECK(band->guest_begin == ImageAddr + 2048);
    CHECK(band->guest_end == ImageAddr + 4096);
}

TEST_CASE("A read that spans the whole image, or misses it, has no band",
          "[video_core][texture_cache][download_band]") {
    const ImageInfo info = TiledInfo(64, 64);
    const u64 size = VideoCommon::CalculateGuestSizeInBytes(info);
    CHECK_FALSE(MakeDownloadBand(info, ImageAddr, ImageAddr, ImageAddr + size).has_value());
    CHECK_FALSE(
        MakeDownloadBand(info, ImageAddr, ImageAddr, ImageAddr + size + 512).has_value());
    CHECK_FALSE(
        MakeDownloadBand(info, ImageAddr, ImageAddr + size, ImageAddr + size + 512).has_value());
    CHECK_FALSE(MakeDownloadBand(info, ImageAddr, ImageAddr + 512, ImageAddr + 512).has_value());
}

TEST_CASE("Mips and compressed formats keep whole-image downloads",
          "[video_core][texture_cache][download_band]") {
    ImageInfo mips = TiledInfo(64, 64);
    mips.resources.levels = 2;
    CHECK_FALSE(MakeDownloadBand(mips, ImageAddr, ImageAddr + 2048, ImageAddr + 2052).has_value());

    ImageInfo compressed = TiledInfo(64, 64);
    compressed.format = PixelFormat::BC1_RGBA_UNORM;
    CHECK_FALSE(
        MakeDownloadBand(compressed, ImageAddr, ImageAddr + 2048, ImageAddr + 2052).has_value());
}

TEST_CASE("A band swizzle writes its rows and leaves the rest of the level",
          "[video_core][texture_cache][download_band]") {
    const ImageInfo info = TiledInfo(64, 64);
    const u32 bytes_per_texel = 4;
    const auto band = MakeDownloadBand(info, ImageAddr, ImageAddr + 2048, ImageAddr + 2052);
    REQUIRE(band.has_value());

    // Row r holds byte value r in every texel. The staging buffer holds the rows of the image.
    std::vector<u8> texels(64 * 64 * bytes_per_texel);
    for (u32 row = 0; row < 64; ++row) {
        std::fill_n(texels.begin() + row * 64 * bytes_per_texel, 64 * bytes_per_texel,
                    static_cast<u8>(row));
    }
    std::vector<u8> whole(VideoCommon::CalculateGuestSizeInBytes(info));
    Tegra::Texture::SwizzleTexture(whole, texels, bytes_per_texel, 64, 64, 1, 0, 0, 1, false);

    const std::span<const u8> band_rows{texels.data() + 8 * 64 * bytes_per_texel,
                                        band->copy.buffer_size};
    std::vector<u8> banded(whole.size(), 0xEE);
    SwizzleDownloadBand(banded, band_rows, info, band->copy);

    const size_t band_begin = band->guest_begin - ImageAddr;
    const size_t band_end = band->guest_end - ImageAddr;
    CHECK(std::equal(banded.begin() + band_begin, banded.begin() + band_end,
                     whole.begin() + band_begin));
    CHECK(std::all_of(banded.begin(), banded.begin() + band_begin,
                      [](u8 byte) { return byte == 0xEE; }));
    CHECK(std::all_of(banded.begin() + band_end, banded.end(),
                      [](u8 byte) { return byte == 0xEE; }));
}

} // Anonymous namespace
