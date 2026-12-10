// SPDX-License-Identifier: GPL-3.0-or-later
// ---- The plan of one slot's swap-out: which slot goes, where its new units land, and each unit's place ----
//
// A swap-out has three steps that need the pack lock: choose the victim, reserve the store's offset,
// and publish the index. Hashing, compression and the reads of store.bin do not (issue #25). This
// header is the first step as a pure function: it takes a slot table (what each candidate slot's
// units are, as the caller's scan found them) and returns the write plan (the victim, the first
// store slot its new units take, and each unit's store slot). It makes no console call, reads no
// guest's memory and touches no swap store, so tools/test_swap_plan.py compiles it on the host and
// runs it with no console, no guest and no store (AC 1 to AC 3).
//
// The store's slots are numbered from 0 and a unit's place is that number + 1, the way the service's
// own tables keep it (0: the unit has no place, SwapZeroUnit: a unit of zeroes). The plan reserves
// the offset of its new units and lays them side by side, in unit order, from there: one append.
#pragma once

#include <cstddef>
#include <cstdint>

namespace Eden::SwapPlan {

// A slot of the guest's memory is 32 units of 64 KiB (the service's SwapUnits and SwapUnit).
inline constexpr std::size_t Units = 32;
// The store's slot of a unit of zeroes: none, as the service's SwapZeroUnit says.
inline constexpr std::uint32_t Zero = 0xFFFFFFFFu;

// What a unit of the slot is, as the scan found it.
enum class Unit : std::uint8_t {
    Stay = 0, // no place in the store: the unit stays in memory (a slot that may go has none)
    Zero,     // every byte is zero: it takes no slot of the store
    Hit,      // the store already holds these bytes (store_slot: its slot + 1)
    New,      // new bytes: the plan appends them at its offset
    Twin,     // the same bytes as an earlier unit of the slot (store_slot: that unit's index)
};

struct UnitEntry {
    Unit units = Unit::Stay;
    std::uint32_t store_slot = 0;
};

// One slot of the guest's memory as the scan found it.
struct SlotEntry {
    bool may_swap = false; // the state and age rules let this slot go
    UnitEntry unit[Units];
};

// The slots a call may choose from: the scanner's candidates, or the one slot being sent out.
struct SlotTable {
    const SlotEntry* slots = nullptr;
    std::size_t count = 0;
};

// The units a guest write changed since the scan. The scan clears the map and a write marks its unit,
// so a unit the map does not name still holds the bytes of its store slot (issue #12).
struct DirtyMap {
    std::uint32_t changed = 0; // a bit for each unit
    void Mark(std::size_t unit) noexcept { changed |= 1u << unit; }
    void Clear() noexcept { changed = 0; }
    bool Has(std::size_t unit) const noexcept { return ((changed >> unit) & 1u) != 0; }
};

// A unit the map does not name keeps the store slot it had at the last swap-out: kept[unit] is that
// slot + 1, Zero for a unit of zeroes, or 0 for none (the scan's own kind stays).
inline void Keep(SlotEntry& slot, const DirtyMap& map, const std::uint32_t* kept) noexcept {
    for (std::size_t unit = 0; unit < Units; ++unit) {
        if (map.Has(unit) || kept[unit] == 0) continue;
        slot.unit[unit] = kept[unit] == Zero ? UnitEntry{Unit::Zero, 0} : UnitEntry{Unit::Hit, kept[unit]};
    }
}

struct WritePlan {
    static constexpr std::size_t None = static_cast<std::size_t>(-1);
    std::size_t victim = None;      // the index of the slot that goes; None when none may
    std::uint32_t offset = 0;       // the first store slot the new units take (0-based); 0 when none
    std::uint32_t units[Units] = {}; // each unit's store slot + 1, or Zero; 0 for a unit that stays
    std::size_t hits = 0;           // units the store already holds
    std::size_t new_units = 0;      // units the plan appends
    std::size_t twins = 0;          // units that take an earlier unit's place
    bool empty() const noexcept { return victim == None; }
};

// A swap-out with no new unit writes no data.
inline bool NeedsWrite(const WritePlan& plan) noexcept { return plan.new_units != 0; }

// The plan for the slot that saves the most writes: the most units the store already holds, then
// the fewest new units, then the lowest index. `first_free`: the store's next free slot, where the
// plan's new units start. A slot that may not go is never the victim.
inline WritePlan Plan(const SlotTable& table, std::uint32_t first_free) noexcept {
    WritePlan plan;
    std::size_t best_hits = 0, best_new = 0;
    for (std::size_t index = 0; index < table.count; ++index) {
        const SlotEntry& slot = table.slots[index];
        if (!slot.may_swap) continue;
        std::size_t hits = 0, fresh = 0;
        for (const UnitEntry& entry : slot.unit) {
            if (entry.units == Unit::Hit) ++hits;
            else if (entry.units == Unit::New) ++fresh;
        }
        if (!plan.empty() && (hits < best_hits || (hits == best_hits && fresh >= best_new))) continue;
        plan.victim = index;
        best_hits = hits;
        best_new = fresh;
    }
    if (plan.empty()) return plan;
    const SlotEntry& slot = table.slots[plan.victim];
    std::size_t fresh = 0;
    for (std::size_t index = 0; index < Units; ++index) {
        const UnitEntry& entry = slot.unit[index];
        switch (entry.units) {
            case Unit::Stay:
                plan.units[index] = 0;
                break;
            case Unit::Zero:
                plan.units[index] = Zero;
                break;
            case Unit::Hit:
                plan.units[index] = entry.store_slot;
                ++plan.hits;
                break;
            case Unit::New:
                // The store slots of the new units, side by side from the offset: one append.
                plan.units[index] = first_free + static_cast<std::uint32_t>(++fresh);
                break;
            case Unit::Twin:
                // The earlier unit is planned first, in unit order; a twin naming no earlier unit
                // has no place (the caller's scan never makes one).
                plan.units[index] = entry.store_slot < index ? plan.units[entry.store_slot] : 0;
                ++plan.twins;
                break;
        }
    }
    plan.new_units = fresh;
    plan.offset = fresh != 0 ? first_free : 0;
    return plan;
}

} // namespace Eden::SwapPlan
