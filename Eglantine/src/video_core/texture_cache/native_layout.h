// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "common/common_types.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/texture_cache/image_base.h"

// #84: the title selectors of the native GPU layout override (zortos293/Lichii nx2 70b294b3e4).
// They live apart from texture_cache.h so the switch gate is testable without a cache.
namespace VideoCommon {

/// The Monolith Switch 2 Editions that hint the Maxwell GOB order on their uploaded surfaces.
[[nodiscard]] inline bool UsesXenobladeLutLayout(u64 program_id) {
    return program_id == 0x0400E95004038001ULL || program_id == 0x0400FF500E34A001ULL ||
           program_id == 0x0400453019AA8001ULL || program_id == 0x0100453019AA8000ULL;
}

inline constexpr u64 TotkNs2eProgramId = 0x0400F2C0115B6001ULL;
inline constexpr u64 BotwNs2eProgramId = 0x04007EF00011E001ULL;

/// The Zelda Switch 2 Editions (TotK, BotW) copy their Switch 1 files' texels into texture storage
/// in the Maxwell GOB order across every single-sample block-linear format and mark their headers
/// with load_store_hint.
[[nodiscard]] inline bool IsZeldaSwitch2Title(u64 program_id) {
    return program_id == TotkNs2eProgramId || program_id == BotwNs2eProgramId;
}

/// Titles whose hinted textures (header word 2 bit 24) hold texels in the Maxwell GOB order.
[[nodiscard]] inline bool UsesHintedMaxwellGob(u64 program_id) {
    return UsesXenobladeLutLayout(program_id) || IsZeldaSwitch2Title(program_id);
}

/// Whether `image` still holds GPU-written native-order contents (not replaced by guest writes or
/// remapped). Retained across GPU writebacks, which keep the bytes in the native GOB order, and
/// across partial tile/layer writes where untouched subregions still hold GPU-written native bytes.
[[nodiscard]] inline bool HasNativeGpuWrittenLayout(const ImageBase& image) noexcept {
    if (!image.info.native_tiling || !image.gpu_written ||
        True(image.flags & (ImageFlagBits::Remapped | ImageFlagBits::GuestReplacedContents))) {
        return false;
    }
    if (False(image.flags & ImageFlagBits::CpuModified)) {
        return true;
    }
    return !image.dirty_ranges.empty() || !image.dirty_layers.empty();
}

/// EDEN_NX2_PORT_NATIVE_LAYOUT: the hinted GOB title set the cache uses. With the switch unset
/// this is the base set, so the Zelda Switch 2 Editions keep the base order.
[[nodiscard]] inline bool UsesPortHintedMaxwellGob(u64 program_id) {
    if (VideoCore::PortSwitches::NativeLayout()) {
        return UsesHintedMaxwellGob(program_id);
    }
    return UsesXenobladeLutLayout(program_id);
}

/// EDEN_NX2_PORT_NATIVE_LAYOUT: whether a hinted surface of this title takes any single-sample
/// block-linear format and any base layer. Off with the switch unset.
[[nodiscard]] inline bool UsesZeldaAnyFormatGob(u64 program_id) {
    return VideoCore::PortSwitches::NativeLayout() && IsZeldaSwitch2Title(program_id);
}

} // namespace VideoCommon
