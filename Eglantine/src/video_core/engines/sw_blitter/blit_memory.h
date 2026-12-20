// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// (EglantinePS5) EDEN_SW_BLIT_LIMIT_MIB (issue #173): the scratch buffers a software blit needs
// and the switch that makes a blit whose largest buffer is over the limit fail softly instead of
// asking the heap for one large contiguous allocation. Pure functions, so the host check in
// src/tests/video_core/sw_blit_memory.cpp runs the bytes SoftwareBlitEngine::Blit runs.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace Tegra::Engines::Blitter {

inline constexpr std::size_t SoftwareBlitIrComponents = 4;
inline constexpr std::uint64_t SoftwareBlitLimitMaxBytes = std::uint64_t{32} << 20;

/// The bytes of the four scratch buffers one blit allocates. The intermediate ones exist only when
/// the copy converts through the float format; the source and destination ones always do.
struct SoftwareBlitBuffers {
    std::size_t src = 0;
    std::size_t dst = 0;
    std::size_t intermediate_src = 0;
    std::size_t intermediate_dst = 0;

    [[nodiscard]] constexpr std::size_t Largest() const noexcept {
        return (std::max)((std::max)(src, dst), (std::max)(intermediate_src, intermediate_dst));
    }
};

[[nodiscard]] inline SoftwareBlitBuffers SoftwareBlitBufferBytes(
    std::uint32_t src_extent_x, std::uint32_t src_extent_y, std::uint32_t dst_extent_x,
    std::uint32_t dst_extent_y, std::uint32_t src_bytes_per_pixel,
    std::uint32_t dst_bytes_per_pixel, bool uses_intermediate) noexcept {
    const std::uint64_t src_pixels = std::uint64_t{src_extent_x} * src_extent_y;
    const std::uint64_t dst_pixels = std::uint64_t{dst_extent_x} * dst_extent_y;
    SoftwareBlitBuffers buffers{};
    buffers.src = src_pixels * src_bytes_per_pixel;
    buffers.dst = dst_pixels * dst_bytes_per_pixel;
    if (uses_intermediate) {
        buffers.intermediate_src =
            src_pixels * SoftwareBlitIrComponents * sizeof(float);
        buffers.intermediate_dst =
            dst_pixels * SoftwareBlitIrComponents * sizeof(float);
    }
    return buffers;
}

/// `env` is the value of EDEN_SW_BLIT_LIMIT_MIB, or null when unset. Returns the limit in bytes,
/// 0 when the switch is off. A value that is not a number or 0 is off; the value is capped at
/// 32 MiB.
[[nodiscard]] inline std::uint64_t SoftwareBlitLimitBytesFor(const char* env) noexcept {
    if (env == nullptr) {
        return 0;
    }
    char* end = nullptr;
    const std::uint64_t mib = std::strtoull(env, &end, 10);
    if (end == env || mib == 0) {
        return 0;
    }
    return (std::min)(mib, SoftwareBlitLimitMaxBytes >> 20) << 20;
}

/// Whether a blit with these buffers may allocate and run. With the switch off (limit 0) it always
/// may. With a limit, a blit whose largest buffer is over the limit fails softly: Blit returns
/// false without asking the heap for the buffer.
[[nodiscard]] inline bool SoftwareBlitFitsLimit(const SoftwareBlitBuffers& buffers,
                                                std::uint64_t limit_bytes) noexcept {
    return limit_bytes == 0 || buffers.Largest() <= limit_bytes;
}

} // namespace Tegra::Engines::Blitter
