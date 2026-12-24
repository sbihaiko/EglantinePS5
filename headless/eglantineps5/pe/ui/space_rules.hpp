// EglantinePS5 - The space check before an item enters the queue: the free space now, the free space
// after the queue, the space missing, and whether the item is accepted. Plain values only, so
// tools/launcher/space_rules_check.cpp builds them without the launcher.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace pe::ui::space_rules
{

struct Verdict
{
    std::uint64_t free_now = 0;
    std::uint64_t free_after = 0;
    std::uint64_t missing = 0;
    bool accept = false;
};

// The item needs its bytes and the queue's bytes, and the spare must stay free after both.
inline Verdict Judge(std::uint64_t free_now, std::uint64_t queue_need, std::uint64_t item_need, std::uint64_t spare)
{
    const std::uint64_t taken = queue_need + item_need;
    const std::uint64_t required = taken + spare;
    Verdict verdict;
    verdict.free_now = free_now;
    verdict.free_after = free_now > taken ? free_now - taken : 0;
    verdict.accept = free_now >= required;
    verdict.missing = verdict.accept ? 0 : required - free_now;
    return verdict;
}

} // namespace pe::ui::space_rules
