// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>

#include "shader_recompiler/shader_info.h"

namespace Vulkan {

/// Returns the typeless storage view for `texture_type`, made with `make` on first use. Without
/// `keyed`, every texture type shares the first view made.
template <typename View, typename Make>
[[nodiscard]] View& TypelessStorageView(std::array<View, Shader::NUM_TEXTURE_TYPES>& views,
                                        bool keyed, Shader::TextureType texture_type, Make&& make) {
    View& view{views[keyed ? static_cast<size_t>(texture_type) : 0]};
    if (!view) {
        view = make(texture_type);
    }
    return view;
}

} // namespace Vulkan
