// EglantinePS5 - The space check's arithmetic: the free space now, the free space after the queue,
// and the space that is missing for an item. Plain values only, so tools/launcher/space_check.cpp
// builds them without the launcher.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace Eden::Remote::space
{

struct Figures
{
    std::uint64_t free_now = 0;
    std::uint64_t free_after_queue = 0;
    std::uint64_t missing = 0;
    bool fits = true;
};

// An item fits when the free space holds the queue's need, the item's need and the spare.
inline Figures Compute(std::uint64_t free_bytes, std::uint64_t queue_need, std::uint64_t item_need,
                       std::uint64_t spare)
{
    const std::uint64_t taken = queue_need + item_need;
    Figures figures;
    figures.free_now = free_bytes;
    figures.free_after_queue = free_bytes > taken ? free_bytes - taken : 0;
    const std::uint64_t required = taken + spare;
    figures.fits = free_bytes >= required;
    figures.missing = figures.fits ? 0 : required - free_bytes;
    return figures;
}

} // namespace Eden::Remote::space
