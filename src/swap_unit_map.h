// SPDX-License-Identifier: GPL-3.0-or-later
// The per-unit map of a slot's 64 KiB units (src/guest_memory_service.inc, "Units";
// EDEN_SWAP_UNIT_MAP, issue #12).
//
// A slot that goes to the swap store in 64 KiB units (UnitsOut) is worked unit by unit each time
// it comes back and goes out again: compression of the unit, its hash, and a lookup of the store.
// Most units come back only to be read, and their bytes are the ones the store already holds. The
// map keeps, for each unit, the place its bytes are in and whether a guest wrote it since that
// place was recorded:
//   known   the store slot + 1 of the unit's bytes, Zero for a unit of zeroes, None for a unit the
//           store does not hold;
//   dirty   a guest wrote the unit since the map recorded it.
// A unit that is not dirty and has a known place goes out again with no work: the pack takes the
// place for its record, and no compression, hash, lookup or data write follows (issue #12, AC 2
// and AC 3). A unit that is dirty, or that the store does not hold, is worked out as before.
//
// The map is made only with the switch on, and used only where a guest write always goes through
// the fault handler that marks it: a slot in units that the GPU does not hold. A write between the
// scan that takes a unit's access away and the pack that sends it out faults, and the fault
// handler marks the unit (AC 4). Where a write could go unseen, the map is not used.
//
// A place is a store slot + 1, and a store that starts over drops every one of them. The map keeps
// the store generation its places are of (`store_gen`, the service's `swap_map_stale`); the caller
// clears the map when the store's generation changed. The caller also checks, before it takes a
// place, that the store still holds it (`ReuseHeld` with the store's slot count): a place that is
// dead is never written into a record.
//
// The map trusts the place the store gave: a unit it reuses is not compressed, hashed or compared
// again, so damage to that store slot's bytes is not detected at pack time. The map never changes
// the record it keeps: `Stored` takes only a value the store writes (a store slot + 1, or Zero),
// and the caller filters the store's other record values before it calls.
//
// This file holds the map and its arithmetic, not the store: the caller records what the store
// holds, and reads back what may go out.
#ifndef EDEN_SWAP_UNIT_MAP_H
#define EDEN_SWAP_UNIT_MAP_H

#include <cstddef>
#include <cstdint>

namespace Eden::SwapUnitMap {

constexpr std::size_t Units = 32; // the 64 KiB units of a 2 MiB slot
constexpr std::uint32_t None = 0; // the store does not hold the unit
constexpr std::uint32_t Zero = 1; // the unit is zeroes: it needs no place

struct Map {
    bool on = false;                 // EDEN_SWAP_UNIT_MAP: off, the map keeps nothing (the base path)
    std::uint32_t dirty = 0;         // a bit for each unit a guest wrote since it was recorded
    std::uint32_t known[Units] = {}; // per unit: the store slot + 1, Zero, or None
    std::uint32_t store_gen = 0;     // the store generation these places are of (the service's
                                     // `swap_map_stale`; a new generation clears the map)

    // The unit's bytes are at `place` (a store slot + 1, or Zero), and nothing has written the
    // unit since: the next pack takes that place as it is. The caller passes only a value the
    // store writes: the record values for "here in memory" and "packed in the slot's piece" are
    // filtered out before this call (UnitMapStore does it for the service).
    void Stored(std::size_t unit, std::uint32_t place) noexcept {
        if (!on || unit >= Units) return;
        known[unit] = place;
        dirty &= ~(1u << unit);
    }
    // A guest wrote the unit: its bytes are not the ones `known` names any more.
    void Written(std::size_t unit) noexcept {
        if (!on || unit >= Units) return;
        known[unit] = None;
        dirty |= 1u << unit;
    }
    // True when the unit can go out with no work; `place` gets what Stored took.
    bool Reuse(std::size_t unit, std::uint32_t* place) const noexcept {
        if (!on || unit >= Units || (dirty >> unit & 1u) != 0 || known[unit] == None) return false;
        *place = known[unit];
        return true;
    }
    // True when the unit can go out with no work and its place is one the store still holds: the
    // zero unit, or a store slot below `held` (the store's slot count). A store that started over
    // makes every place dead, and a record that was never a store's (a "here in memory" or
    // "packed in the slot's piece" value) names none. Such a place is not handed out: the caller
    // works the unit out again.
    bool ReuseHeld(std::size_t unit, std::uint32_t held, std::uint32_t* place) const noexcept {
        if (!Reuse(unit, place)) return false;
        return *place == Zero || *place <= held;
    }
    // True when the next pack must work the unit out: written, or with no place in the store.
    bool Due(std::size_t unit) const noexcept {
        if (!on) return unit < Units;
        return unit < Units && (known[unit] == None || (dirty >> unit & 1u) != 0);
    }
    // The units the next pack must work on.
    std::uint32_t DueMask() const noexcept {
        if (!on) return 0xFFFFFFFFu;
        std::uint32_t due = 0;
        for (std::size_t unit = 0; unit < Units; ++unit)
            if (known[unit] == None || (dirty >> unit & 1u) != 0) due |= 1u << unit;
        return due;
    }
    // The slot's units are none of the map's any more (it was made whole, or its memory is gone).
    void Clear() noexcept {
        dirty = 0;
        for (auto& place : known) place = None;
    }
};

} // namespace Eden::SwapUnitMap

#endif // EDEN_SWAP_UNIT_MAP_H
