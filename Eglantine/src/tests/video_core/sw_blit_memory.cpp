// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// EDEN_SW_BLIT_LIMIT_MIB (issue #173): a software blit whose scratch buffers do not fit the limit
// fails softly instead of allocating one large contiguous buffer with operator new (16 MiB with a
// 2 MiB largest free block ended the session with std::bad_alloc on GPUBack).

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include "video_core/engines/sw_blitter/blit_memory.h"

using Tegra::Engines::Blitter::SoftwareBlitBufferBytes;
using Tegra::Engines::Blitter::SoftwareBlitFitsLimit;
using Tegra::Engines::Blitter::SoftwareBlitLimitBytesFor;

namespace {

constexpr std::uint64_t MiB = std::uint64_t{1} << 20;

} // namespace

TEST_CASE("SoftwareBlit: one 2048x2048 RGBA8 copy needs 16 MiB buffers and 64 MiB intermediates",
          "[video_core][host check]") {
    const auto buffers = SoftwareBlitBufferBytes(2048, 2048, 2048, 2048, 4, 4, true);
    REQUIRE(buffers.src == 16 * MiB);
    REQUIRE(buffers.dst == 16 * MiB);
    REQUIRE(buffers.intermediate_src == 64 * MiB);
    REQUIRE(buffers.intermediate_dst == 64 * MiB);
    REQUIRE(buffers.Largest() == 64 * MiB);
    const auto same_format = SoftwareBlitBufferBytes(2048, 2048, 2048, 2048, 4, 4, false);
    REQUIRE(same_format.Largest() == 16 * MiB);
}

TEST_CASE("SoftwareBlit: the switch is off by default and reads a MiB limit",
          "[video_core][host check]") {
    REQUIRE(SoftwareBlitLimitBytesFor(nullptr) == 0);
    REQUIRE(SoftwareBlitLimitBytesFor("") == 0);
    REQUIRE(SoftwareBlitLimitBytesFor("0") == 0);
    REQUIRE(SoftwareBlitLimitBytesFor("abc") == 0);
    REQUIRE(SoftwareBlitLimitBytesFor("2") == 2 * MiB);
    REQUIRE(SoftwareBlitLimitBytesFor("64") == 32 * MiB);
}

TEST_CASE("SoftwareBlit: a 16 MiB blit fails softly at a 2 MiB limit",
          "[video_core]") {
    const auto buffers = SoftwareBlitBufferBytes(2048, 2048, 2048, 2048, 4, 4, false);
    REQUIRE(buffers.Largest() == 16 * MiB);
    REQUIRE_FALSE(SoftwareBlitFitsLimit(buffers, SoftwareBlitLimitBytesFor("2")));
    REQUIRE(SoftwareBlitFitsLimit(buffers, SoftwareBlitLimitBytesFor("16")));
    REQUIRE(SoftwareBlitFitsLimit(buffers, SoftwareBlitLimitBytesFor(nullptr)));
}
