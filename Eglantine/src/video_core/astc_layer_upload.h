// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// (EglantinePS5) EDEN_ASTC_LAYER_UPLOAD_MIB (issue #173): the layer upload's group size, and the
// layers one staging request takes. Pure functions, so the host check in
// src/tests/video_core/astc_layer_upload.cpp runs the bytes the texture cache runs.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace VideoCore {

/// The group size of a Switch 2 title when the environment does not name one.
inline constexpr std::uint64_t AstcLayerSwitch2DefaultBytes = std::uint64_t{8} << 20;

/// `env` is the value of EDEN_ASTC_LAYER_UPLOAD_MIB, or null when unset. Returns the group size in
/// bytes, 0 when the layer upload is off. An explicit value takes the place of the Switch 2 default.
[[nodiscard]] inline std::uint64_t AstcLayerUploadBytesFor(const char* env, bool switch2) noexcept {
    if (env == nullptr) {
        return switch2 ? AstcLayerSwitch2DefaultBytes : 0;
    }
    const std::uint64_t mib = std::strtoull(env, nullptr, 10);
    return mib == 0 ? 0 : (std::min)(mib, std::uint64_t{32}) << 20;
}

/// The layers one staging request takes: as many as fit `group_bytes`, and no more than the pool's
/// largest free block when it is known (`largest_free` of 0). A layer larger than the block still
/// takes one layer, the smallest group.
[[nodiscard]] inline std::size_t AstcLayerGroupLayers(std::uint64_t group_bytes,
                                                      std::uint64_t layer_bytes,
                                                      std::uint64_t largest_free) noexcept {
    const std::uint64_t cap = largest_free != 0 ? (std::min)(group_bytes, largest_free) : group_bytes;
    return static_cast<std::size_t>(
        (std::max)(std::uint64_t{1}, cap / (std::max)(layer_bytes, std::uint64_t{1})));
}

/// EDEN_ASTC_BC_LAYER_UPLOAD: an ASTC array the runtime transcodes to BC instead of decoding to
/// RGBA8 takes the layer path too. Unset: on for a Switch 2 title, as the layer upload default of
/// issue #173 item 1, and off otherwise. "0" turns it off, "1" turns it on.
[[nodiscard]] inline bool AstcBcLayerUploadEnabledFor(const char* env, bool switch2) noexcept {
    if (env == nullptr) {
        return switch2;
    }
    return env[0] == '1' && env[1] == '\0';
}

/// Whether an upload takes the layer path: the RGBA8 decode path, or a BC transcode when its switch
/// is on.
[[nodiscard]] inline bool AstcUploadsByLayer(bool layer_upload_on, bool decodes_by_layer,
                                            bool bc_layer_upload, bool transcodes_to_bc) noexcept {
    return layer_upload_on && (decodes_by_layer || (bc_layer_upload && transcodes_to_bc));
}

/// EDEN_ASTC_BC_LAYER_UPLOAD, read once.
[[nodiscard]] inline bool AstcBcLayerUploadEnabled(bool switch2) noexcept {
    static const char* const env = std::getenv("EDEN_ASTC_BC_LAYER_UPLOAD");
    return AstcBcLayerUploadEnabledFor(env, switch2);
}

} // namespace VideoCore
