// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_UP_PACK_REFUSAL_FIT=1: after a refused allocation, the recovery asks for twice the refused
// size, rounded up to 2 MiB, with a floor of 8 MiB. Read once at start, default off: with the
// switch unset the recovery keeps its old ask.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <limits>

namespace Eden::RefusalFit {

inline constexpr std::uint64_t SlotBytes = std::uint64_t{2} << 20;
inline constexpr std::uint64_t MinimumBytes = std::uint64_t{8} << 20;

// Twice the refused size, rounded up to a 2 MiB slot, with a floor of 8 MiB. A value near the
// top of the range stays at the largest 2 MiB-aligned size instead of wrapping.
constexpr std::uint64_t RoundedAsk(std::uint64_t refused) noexcept {
    constexpr std::uint64_t largest_aligned =
        std::numeric_limits<std::uint64_t>::max() & ~(SlotBytes - 1);
    if (refused >= largest_aligned / 2) return largest_aligned;
    const std::uint64_t twice = refused * 2;
    const std::uint64_t wanted = twice < MinimumBytes ? MinimumBytes : twice;
    const std::uint64_t rounded = (wanted + SlotBytes - 1) & ~(SlotBytes - 1);
    return rounded > largest_aligned ? largest_aligned : rounded;
}

inline bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* value = std::getenv("EDEN_UP_PACK_REFUSAL_FIT");
        return value != nullptr && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}

} // namespace Eden::RefusalFit
