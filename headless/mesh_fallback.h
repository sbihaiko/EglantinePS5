// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_NX2_FORCE_MESH_FALLBACK: Switch 2 titles take the compute fallback for task/mesh draws.
//
// On a base PS5, Hyrule Warriors: Age of Imprisonment (04003F40232DE000) stalled on native
// task/mesh draws (about 29 frames of every 600 took 934 ms, 15 to 25 FPS); the compute
// fallback gave 59.9 FPS with a worst frame of 23 ms (#178, shared with #175). Ocarina of Time
// also takes the fallback by default: native task/mesh draws end the process without a signal
// ~2 s after its opening movie on the pinned RADV.
//
// The title-ID default applies only when the switch is unset; an explicit value wins. The switch
// uses env_file.h's spelling: set, non-empty and not "0" turns the fallback on. This header
// holds the pure rule so host checks can reach it.
#pragma once
#include <cstdint>

namespace Eden::MeshFallback {

inline constexpr const char* kSwitch = "EDEN_NX2_FORCE_MESH_FALLBACK";

// Switch 2 title ids are program ids 0400... (the same test as settings_store.h).
inline constexpr bool IsSwitch2Title(std::uint64_t title_id) noexcept {
    return (title_id >> 56) == 0x04;
}

// The switch asks for the compute fallback: set, non-empty and not "0".
inline constexpr bool Requested(const char* value) noexcept {
    return value != nullptr && value[0] != '\0' && !(value[0] == '0' && value[1] == '\0');
}

// One reading of the switch for a title.
struct Decision {
    // Task/mesh draws take the compute fallback.
    bool fallback = false;
    // The title ID chose the fallback because no switch value was set. main sets the switch for
    // the core and clears it at the end of the launch.
    bool title_default = false;
};

// The decision for one title and one environment value (nullptr when the switch is unset).
inline constexpr Decision Decide(std::uint64_t title_id, const char* value) noexcept {
    if (value != nullptr) return {Requested(value), false};
    const bool switch2 = IsSwitch2Title(title_id);
    return {switch2, switch2};
}

} // namespace Eden::MeshFallback
