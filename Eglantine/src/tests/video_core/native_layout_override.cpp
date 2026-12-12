// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_port_switches.h"
#include "video_core/texture_cache/image_base.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/native_layout.h"
#include "video_core/texture_cache/stale_pages.h"
#include "video_core/textures/texture.h"

namespace {

using VideoCommon::BotwNs2eProgramId;
using VideoCommon::IsZeldaSwitch2Title;
using VideoCommon::TotkNs2eProgramId;
using VideoCommon::UsesHintedMaxwellGob;

/// A Xenoblade Switch 2 Edition that the base already reads in the Maxwell GOB order.
constexpr u64 Xenoblade2 = 0x0400E95004038001ULL;
/// A title outside the hinted GOB set.
constexpr u64 MarioKartWorld = 0x0400C3F00006E000ULL;

void SetNativeLayoutSwitch(const char* value) {
#ifdef _WIN32
    _putenv_s("EDEN_NX2_PORT_NATIVE_LAYOUT", value != nullptr ? value : "");
#else
    if (value != nullptr) {
        setenv("EDEN_NX2_PORT_NATIVE_LAYOUT", value, 1);
    } else {
        unsetenv("EDEN_NX2_PORT_NATIVE_LAYOUT");
    }
#endif
}

Tegra::Texture::TICEntry HintedBlockLinear(Tegra::Texture::TextureFormat format) {
    using namespace Tegra::Texture;
    TICEntry tic{.raw = {}};
    tic.format.Assign(format);
    tic.r_type.Assign(ComponentType::UNORM);
    tic.g_type.Assign(ComponentType::UNORM);
    tic.b_type.Assign(ComponentType::UNORM);
    tic.a_type.Assign(ComponentType::UNORM);
    tic.texture_type.Assign(TextureType::Texture2D);
    tic.header_version.Assign(TICHeaderVersion::BlockLinear);
    tic.width_minus_one.Assign(63);
    tic.height_minus_1.Assign(63);
    // Header word 2 bit 24 is the load/store hint.
    tic.raw[1] |= u64{1} << 24;
    return tic;
}

/// A native-tiled image the GPU wrote, untracked by a cache.
VideoCommon::ImageBase NativeGpuImage() {
    VideoCommon::ImageInfo info{};
    info.type = VideoCommon::ImageType::e2D;
    info.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
    info.size = {64, 64, 1};
    info.resources = {1, 1};
    info.block = {0, 0, 0};
    info.num_samples = 1;
    info.native_tiling = true;
    VideoCommon::ImageBase image{info, 0x100000, 0x10000};
    image.flags = VideoCommon::ImageFlagBits::GpuModified;
    image.gpu_written = true;
    return image;
}

} // namespace

TEST_CASE("EDEN_NX2_PORT_NATIVE_LAYOUT is off when unset and reads the environment",
          "[video_core][native_layout]") {
    SetNativeLayoutSwitch(nullptr);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(VideoCore::PortSwitches::NativeLayout());

    SetNativeLayoutSwitch("1");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(VideoCore::PortSwitches::NativeLayout());

    SetNativeLayoutSwitch("0");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(VideoCore::PortSwitches::NativeLayout());

    SetNativeLayoutSwitch(nullptr);
    VideoCore::PortSwitches::ReadSwitch();
}

TEST_CASE("With EDEN_NX2_PORT_NATIVE_LAYOUT off the hinted GOB titles are the base set",
          "[video_core][native_layout]") {
    VideoCore::PortSwitches::g_native_layout.store(false, std::memory_order_relaxed);
    // The base reads the Xenoblade Switch 2 Editions in the Maxwell GOB order...
    CHECK(VideoCommon::UsesPortHintedMaxwellGob(Xenoblade2));
    // ...and leaves the Zelda Switch 2 Editions on the base path.
    CHECK_FALSE(VideoCommon::UsesPortHintedMaxwellGob(TotkNs2eProgramId));
    CHECK_FALSE(VideoCommon::UsesPortHintedMaxwellGob(BotwNs2eProgramId));
    CHECK_FALSE(VideoCommon::UsesZeldaAnyFormatGob(TotkNs2eProgramId));
    CHECK_FALSE(VideoCommon::UsesZeldaAnyFormatGob(BotwNs2eProgramId));
    // The selectors themselves name the titles; only the switch gate hides them.
    CHECK(IsZeldaSwitch2Title(TotkNs2eProgramId));
    CHECK(UsesHintedMaxwellGob(TotkNs2eProgramId));
}

TEST_CASE("EDEN_NX2_PORT_NATIVE_LAYOUT turns on the Zelda hinted GOB titles",
          "[video_core][native_layout]") {
    VideoCore::PortSwitches::g_native_layout.store(true, std::memory_order_relaxed);
    CHECK(VideoCommon::UsesPortHintedMaxwellGob(TotkNs2eProgramId));
    CHECK(VideoCommon::UsesPortHintedMaxwellGob(BotwNs2eProgramId));
    CHECK(VideoCommon::UsesPortHintedMaxwellGob(Xenoblade2));
    CHECK_FALSE(VideoCommon::UsesPortHintedMaxwellGob(MarioKartWorld));
    CHECK(VideoCommon::UsesZeldaAnyFormatGob(TotkNs2eProgramId));
    CHECK(VideoCommon::UsesZeldaAnyFormatGob(BotwNs2eProgramId));
    CHECK_FALSE(VideoCommon::UsesZeldaAnyFormatGob(Xenoblade2));
    CHECK_FALSE(VideoCommon::UsesZeldaAnyFormatGob(MarioKartWorld));
    VideoCore::PortSwitches::g_native_layout.store(false, std::memory_order_relaxed);
}

TEST_CASE("The Zelda any-format rule widens IsMaxwellGobUpload",
          "[video_core][native_layout]") {
    using Tegra::Texture::TextureFormat;
    using Tegra::Texture::TextureType;

    // A colour format on a hinted 2D surface: the base rule reads only block-compressed art.
    auto colour = HintedBlockLinear(TextureFormat::A8B8G8R8);
    const VideoCommon::ImageInfo colour_info{colour};
    CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(colour_info, colour));
    CHECK(VideoCommon::IsMaxwellGobUpload(colour_info, colour, true));

    // A hinted array whose first layer is not layer 0: the base rule rejects it.
    auto layered = HintedBlockLinear(TextureFormat::R8);
    layered.layer_base_0_2.Assign(2);
    const VideoCommon::ImageInfo layered_info{layered};
    CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(layered_info, layered));
    CHECK(VideoCommon::IsMaxwellGobUpload(layered_info, layered, true));

    // A hinted volume in a format and size the Xenoblade rule does not name.
    auto volume = HintedBlockLinear(TextureFormat::DXT45);
    volume.texture_type.Assign(TextureType::Texture3D);
    volume.width_minus_one.Assign(31);
    volume.height_minus_1.Assign(31);
    volume.depth_minus_1.Assign(31);
    const VideoCommon::ImageInfo volume_info{volume};
    CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(volume_info, volume));
    CHECK(VideoCommon::IsMaxwellGobUpload(volume_info, volume, true));

    // Without the hint neither rule reads the surface in the Maxwell order.
    auto plain = HintedBlockLinear(TextureFormat::A8B8G8R8);
    plain.raw[1] &= ~(u64{1} << 24);
    const VideoCommon::ImageInfo plain_info{plain};
    CHECK_FALSE(VideoCommon::IsMaxwellGobUpload(plain_info, plain, true));
}

TEST_CASE("StalePages reports whether any page in a range is marked",
          "[video_core][native_layout]") {
    constexpr u64 page = VideoCommon::StalePages::STALE_PAGE_SIZE;
    VideoCommon::StalePages pages;
    CHECK_FALSE(pages.Any(0, page));
    CHECK_FALSE(pages.Any(0, 0));
    pages.Mark(2 * page, page, [](u64, u64) {});
    CHECK(pages.Any(0, 4 * page));
    CHECK(pages.Any(3 * page - 1, 2));
    CHECK_FALSE(pages.Any(3 * page, 2 * page));
}

TEST_CASE("A native GPU-written image retires its layout override on guest writes",
          "[video_core][native_layout]") {
    using namespace VideoCommon;

    CHECK(HasNativeGpuWrittenLayout(NativeGpuImage()));

    SECTION("An image without native tiling never holds the override") {
        auto image = NativeGpuImage();
        image.info.native_tiling = false;
        CHECK_FALSE(HasNativeGpuWrittenLayout(image));
    }
    SECTION("An image the GPU did not write holds nothing native") {
        auto image = NativeGpuImage();
        image.gpu_written = false;
        CHECK_FALSE(HasNativeGpuWrittenLayout(image));
    }
    SECTION("A guest CPU write retires the override") {
        auto image = NativeGpuImage();
        image.flags |= ImageFlagBits::CpuModified;
        CHECK_FALSE(HasNativeGpuWrittenLayout(image));
    }
    SECTION("A guest write that replaced the whole image retires the override") {
        auto image = NativeGpuImage();
        image.flags |= ImageFlagBits::CpuModified | ImageFlagBits::GuestReplacedContents;
        CHECK_FALSE(HasNativeGpuWrittenLayout(image));
    }
    SECTION("A remapped image retires the override") {
        auto image = NativeGpuImage();
        image.flags |= ImageFlagBits::Remapped;
        CHECK_FALSE(HasNativeGpuWrittenLayout(image));
    }
    SECTION("A partial sparse-tile write keeps the override in untouched tiles") {
        auto image = NativeGpuImage();
        image.flags |= ImageFlagBits::CpuModified;
        image.dirty_ranges.emplace_back(0, 64);
        CHECK(HasNativeGpuWrittenLayout(image));
    }
    SECTION("A partial layered write keeps the override in untouched layers") {
        auto image = NativeGpuImage();
        image.flags |= ImageFlagBits::CpuModified;
        image.dirty_layers.assign(1, 0b1);
        CHECK(HasNativeGpuWrittenLayout(image));
    }
}
