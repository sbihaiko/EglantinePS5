#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the per-unit swap map (src/swap_unit_map.h), issue #12.

A slot that goes to the swap store in 64 KiB units is worked out unit by unit each time it goes:
zstd, a hash, a lookup and often a data write. The map keeps, for each unit, the place its bytes
are in and whether a guest wrote it since. A unit that no write has reached goes out again from
the place the map remembers, with no work; a unit a guest wrote is worked out as before (AC 2 and
AC 3). The header holds the map and its arithmetic alone: no console, no guest, no store. This
test compiles it on the host and runs it.

The test also plays the race of AC 4: a scan finds every unit clean, a write marks one, and the
pack that follows takes that one unit and no other; a write that comes after the pack leaves its
unit due for the next pack. Neither can be lost. With the switch off the map keeps nothing, so
every unit is due: that is the base path the service keeps when EDEN_SWAP_UNIT_MAP is unset.

A CPU struct cannot show the service's lock: marking the struct, then storing it, always works. So
the test reads the service too. The host check (`UnitMapLockCheck` in `eden_swap_check`) runs the
pack's map work under a real slot lock while a second thread contends for it, and the fault
handler marks a unit through `UnitMapMarkWritten`, which refuses a slot that is not locked. A map
whose place the store dropped is not reused, and a map made for a smaller range grows (its pointer
and its slot count are published together).

The test also reads the source: the header includes only standard headers, the service reads
EDEN_SWAP_UNIT_MAP once and leaves it off by default, the pack passes the map to UnitsOut, and the
fault handler marks the unit a write reaches. The swap store's on-disk format does not change: a
unit's record is still the store slot + 1, the zero unit, or a packed piece, so a store written
with the switch on reads with the switch off.
"""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "swap_unit_map.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"
MEMORY_PAGES = ROOT / "src" / "memory_pages.cpp"

PROGRAM = r'''
#include "swap_unit_map.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>

using Eden::SwapUnitMap::Map;
using Eden::SwapUnitMap::None;
using Eden::SwapUnitMap::Units;
using Eden::SwapUnitMap::Zero;

// A map with the switch on and every unit in the store, unit u at place 100 + u.
static Map StoredSlot() {
    Map map;
    map.on = true;
    for (std::size_t unit = 0; unit < Units; ++unit)
        map.Stored(unit, static_cast<std::uint32_t>(100 + unit));
    return map;
}

// AC 2: a slot with no changed unit causes no data write. Every unit is clean, so the pack has
// nothing due and each unit goes out from its place.
static int CleanCase() {
    Map map = StoredSlot();
    if (map.DueMask() != 0) {
        std::fprintf(stderr, "clean: DueMask=%#x, every unit would be written\n",
                     static_cast<unsigned>(map.DueMask()));
        return 1;
    }
    for (std::size_t unit = 0; unit < Units; ++unit) {
        std::uint32_t place = 0;
        if (map.Due(unit) || !map.Reuse(unit, &place) || place != 100 + unit) {
            std::fprintf(stderr, "clean: unit %zu is not reused from its place\n", unit);
            return 2;
        }
    }
    std::puts("clean ok");
    return 0;
}

// AC 3: a slot with changed units writes only those units. Two units were written: they are due,
// and the other 30 still go out from their places.
static int ChangedCase() {
    Map map = StoredSlot();
    map.Written(5);
    map.Written(19);
    const std::uint32_t expected = (1u << 5) | (1u << 19);
    if (map.DueMask() != expected) {
        std::fprintf(stderr, "changed: DueMask=%#x, expected %#x\n",
                     static_cast<unsigned>(map.DueMask()), static_cast<unsigned>(expected));
        return 1;
    }
    for (std::size_t unit = 0; unit < Units; ++unit) {
        std::uint32_t place = 0;
        const bool due = map.Due(unit);
        if (due != ((expected >> unit & 1u) != 0)) {
            std::fprintf(stderr, "changed: unit %zu due=%d\n", unit, due ? 1 : 0);
            return 2;
        }
        if (!due && !map.Reuse(unit, &place)) {
            std::fprintf(stderr, "changed: unit %zu is not reused\n", unit);
            return 3;
        }
    }
    std::puts("changed ok");
    return 0;
}

// AC 4: a guest write between the scan and the pack marks its unit. The scan finds nothing due; the
// write marks unit 7; the pack that follows takes unit 7 and no other. A write after the pack marks
// unit 9, which stays due for the next pack: neither write is lost.
static int RaceCase() {
    Map map = StoredSlot();
    if (map.DueMask() != 0) {
        std::fprintf(stderr, "race: the scan found a unit due\n");
        return 1;
    }
    map.Written(7); // (the guest write faults, and UnitBack marks the unit)
    if (map.DueMask() != (1u << 7)) {
        std::fprintf(stderr, "race: after the write DueMask=%#x, expected %#x\n",
                     static_cast<unsigned>(map.DueMask()), 1u << 7);
        return 2;
    }
    map.Stored(7, 900); // (the pack rewrites the unit, at a new place)
    if (map.DueMask() != 0) {
        std::fprintf(stderr, "race: the written unit is still due after the pack\n");
        return 3;
    }
    map.Written(9); // (a write that reaches the slot after the pack)
    if (map.DueMask() != (1u << 9)) {
        std::fprintf(stderr, "race: the later write is lost, DueMask=%#x\n",
                     static_cast<unsigned>(map.DueMask()));
        return 4;
    }
    std::puts("race ok");
    return 0;
}

// A clean unit whose place the store dropped (it started over, or the record was never a store's)
// is not reused: the map hands out only a place the store still holds (`held` is its slot count).
static int DroppedPlaceCase() {
    Map map = StoredSlot(); // (unit u at place 100 + u)
    std::uint32_t place = 0;
    if (map.ReuseHeld(7, 106, &place) || map.ReuseHeld(7, 99, &place)) {
        std::fprintf(stderr, "dropped: a unit was reused from a place the store dropped\n");
        return 1;
    }
    if (!map.ReuseHeld(7, 107, &place) || place != 107) {
        std::fprintf(stderr, "dropped: a unit the store holds is not reused\n");
        return 2;
    }
    map.Stored(1, Zero);
    if (!map.ReuseHeld(1, 0, &place) || place != Zero) {
        std::fprintf(stderr, "dropped: the zero unit needs no store slot\n");
        return 3;
    }
    map.Written(9);
    if (map.ReuseHeld(9, 1000, &place)) {
        std::fprintf(stderr, "dropped: a written unit was reused\n");
        return 4;
    }
    std::puts("dropped ok");
    return 0;
}

// A unit of zeroes has a place of its own, and a unit the store does not hold is due.
static int PlaceCase() {
    Map map;
    map.on = true;
    map.Stored(0, Zero);
    std::uint32_t place = 0;
    if (!map.Reuse(0, &place) || place != Zero) {
        std::fprintf(stderr, "place: a unit of zeroes is not reused as a zero unit\n");
        return 1;
    }
    if (map.Reuse(1, &place) || !map.Due(1)) {
        std::fprintf(stderr, "place: unit 1, which the store does not hold, is not due\n");
        return 2;
    }
    map.Stored(1, None);
    if (map.DueMask() != (0xFFFFFFFFu & ~1u)) { // (only unit 0 has a place)
        std::fprintf(stderr, "place: a unit the store does not hold is not due\n");
        return 3;
    }
    std::puts("place ok");
    return 0;
}

// Clearing the map makes every unit due: a slot made whole starts over.
static int ClearCase() {
    Map map = StoredSlot();
    map.Written(2);
    map.Clear();
    if (map.DueMask() != 0xFFFFFFFFu) {
        std::fprintf(stderr, "clear: DueMask=%#x, expected every unit\n",
                     static_cast<unsigned>(map.DueMask()));
        return 1;
    }
    std::uint32_t place = 0;
    if (map.Reuse(2, &place)) {
        std::fprintf(stderr, "clear: a unit survived the clear\n");
        return 2;
    }
    std::puts("clear ok");
    return 0;
}

// The map keeps the store's own number, unchanged: a small store slot + 1 is not read as the zero
// unit, and Zero comes back as Zero. (The on-disk format does not change and no record type can be
// confused with another in the map.)
static int ExactCase() {
    Map map;
    map.on = true;
    map.Stored(0, 3); // (the store slot 2, + 1)
    map.Stored(1, Zero);
    std::uint32_t place = 0;
    if (!map.Reuse(0, &place) || place != 3) {
        std::fprintf(stderr, "exact: a store slot + 1 came back as %u, not 3\n", place);
        return 1;
    }
    if (!map.Reuse(1, &place) || place != Zero) {
        std::fprintf(stderr, "exact: a unit of zeroes came back as %u, not Zero\n", place);
        return 2;
    }
    if (map.known[0] != 3 || map.known[1] != Zero) {
        std::fprintf(stderr, "exact: the map changed the store's number\n");
        return 3;
    }
    std::puts("exact ok");
    return 0;
}

// AC 1, the base path: with the switch off the map keeps nothing, so every unit is worked out even
// when nothing was written. This is the current code's cost that the map removes.
static int SwitchOffCase() {
    Map map; // (on = false)
    map.Stored(0, 100);
    map.Written(1);
    std::uint32_t place = 0;
    if (map.Reuse(0, &place) || !map.Due(0) || map.DueMask() != 0xFFFFFFFFu) {
        std::fprintf(stderr, "switch off: the map kept something\n");
        return 1;
    }
    std::puts("switch off ok");
    return 0;
}

// A unit with no place in the slot does not touch the map's words.
static int BoundsCase() {
    Map map;
    map.on = true;
    map.Stored(Units, 1);
    map.Written(Units + 5);
    std::uint32_t place = 0;
    if (map.Reuse(Units, &place) || map.DueMask() != 0xFFFFFFFFu) {
        std::fprintf(stderr, "bounds: a unit past the slot changed the map\n");
        return 1;
    }
    std::puts("bounds ok");
    return 0;
}

int main() {
    int failed = 0;
    failed += CleanCase();
    failed += ChangedCase();
    failed += RaceCase();
    failed += PlaceCase();
    failed += DroppedPlaceCase();
    failed += ClearCase();
    failed += ExactCase();
    failed += SwitchOffCase();
    failed += BoundsCase();
    if (failed != 0) {
        std::printf("failed %d\n", failed);
        return 1;
    }
    std::puts("unit map ok");
    return 0;
}
'''


def _compiler():
    for name in (os.environ.get("CXX"), "clang++-18", "clang++", "g++"):
        if name and shutil.which(name):
            return name
    pytest.skip("no C++ compiler (CXX, clang++-18, clang++ or g++)")


@pytest.fixture(scope="module")
def check():
    compiler = _compiler()
    with tempfile.TemporaryDirectory(prefix="eden-swap-unit-map-") as work:
        work = pathlib.Path(work)
        (work / "check.cpp").write_text(PROGRAM)
        binary = work / "check"
        built = subprocess.run(
            [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
             "-I", str(ROOT / "src"), str(work / "check.cpp"), "-o", str(binary)],
            capture_output=True, text=True, timeout=120)
        assert built.returncode == 0, built.stderr
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


def _ok(check, marker):
    assert check.returncode == 0, check.stdout + check.stderr
    assert marker in check.stdout, check.stdout + check.stderr


def test_a_slot_with_no_changed_unit_writes_nothing(check):
    _ok(check, "clean ok")


def test_a_slot_with_changed_units_writes_only_those_units(check):
    _ok(check, "changed ok")


def test_a_write_between_the_scan_and_the_pack_is_not_lost(check):
    _ok(check, "race ok")


def test_a_zero_unit_and_an_unknown_unit(check):
    _ok(check, "place ok")


def test_a_unit_whose_place_the_store_dropped_is_worked_out(check):
    _ok(check, "dropped ok")


def test_clearing_the_map_makes_every_unit_due(check):
    _ok(check, "clear ok")


def test_a_unit_keeps_the_store_slot_number_exactly(check):
    _ok(check, "exact ok")


def test_the_switch_off_keeps_the_base_path(check):
    _ok(check, "switch off ok")


def test_a_unit_past_the_slot_does_not_touch_the_map(check):
    _ok(check, "bounds ok")


def test_the_header_includes_only_standard_headers():
    text = HEADER.read_text()
    includes = {line.split("<", 1)[1].rstrip(">\n") for line in text.splitlines()
                if line.startswith("#include")}
    assert includes == {"cstddef", "cstdint"}, includes
    for word in ("pwrite", "pread", "mprotect", "LZ4", "zstd", "ZSTD", "fopen"):
        assert word not in text, f"the unit map names {word}"


def test_the_switch_is_read_once_and_off_by_default():
    service = SERVICE.read_text()
    assert service.count('EnvOr("EDEN_SWAP_UNIT_MAP", 0)') == 1, \
        "EDEN_SWAP_UNIT_MAP is not read exactly once"
    assert "swap_unit_map_on = EnvOr(\"EDEN_SWAP_UNIT_MAP\", 0) != 0;" in service, \
        "EDEN_SWAP_UNIT_MAP is not read once, off by default"
    assert "bool swap_unit_map_on = false;" in service, "the switch does not default to off"


def test_the_pack_and_the_fault_handler_use_the_map():
    service = SERVICE.read_text()
    assert '#include "swap_unit_map.h"' in MEMORY_PAGES.read_text(), \
        "the service does not include the header"
    assert "Eden::SwapUnitMap::Map" in service, "the service does not hold the map"
    assert "UnitMapFor(" in service, "the service has no map lookup for a slot"
    assert "UnitMapStore(" in service, "the service does not record what the store holds"
    assert "map->Written(" in service, "the fault handler does not mark a written unit"
    assert re.search(r"UnitsOut\([^;]*map\)", service, re.S), \
        "UnitsOut is not given the map"


def test_the_map_is_published_after_its_units_are_filled():
    # PackPass fills every map and then publishes the pointer with a release store; UnitMapFor
    # reads it with an acquire load, so a reader on another thread never sees an `on == false` map.
    service = SERVICE.read_text()
    assert "unit_map.store(maps, std::memory_order_release);" in service, \
        "the map's pointer is not published with a release store"
    assert "unit_map.load(std::memory_order_acquire)" in service, \
        "the map's pointer is not read with an acquire load"
    start = service.index("new (std::nothrow) Eden::SwapUnitMap::Map[slots]")
    fill = service.index("map_array[i].on = true;", start)
    publish = service.index("unit_map.store(maps, std::memory_order_release);", start)
    assert fill < publish, "the pointer is published before the maps are filled"


def test_the_map_grows_when_a_later_pass_has_more_slots():
    # One PackPass call sized the map by the slots it saw; a later pass may see a range with more.
    # The map grows, and its slot count travels with its pointer in one word: a reader that loaded
    # one without the other would name a map past its array.
    service = SERVICE.read_text()
    assert "struct UnitMapTable" in service, "the map's slot count is not published with the pointer"
    assert "slots > table->slots" in service, "a pass with more slots does not grow the map"
    assert "slot >= table->slots" in service, "UnitMapFor bounds by a count that is not the table's"
    assert "unit_map_retired.push_back(table);" in service, \
        "a table a reader may still hold is freed at once"


def test_the_store_generation_clears_the_map():
    # A place the map remembers is a store slot + 1. The store starting over (or its hot copy
    # renumbering the slots) makes every place dead; the map clears when it sees the new
    # generation. UnitsOut also checks that the place is one the store still holds.
    service = SERVICE.read_text()
    assert "swap_map_stale" in service, "the store's generation is not named"
    assert "maps[slot].store_gen != stale" in service, "the map does not clear on a new generation"
    assert "ReuseHeld(" in service, "UnitsOut reuses a place without checking the store holds it"
    assert "map->Reuse(unit, &place)" not in service, \
        "a place is reused without checking the store still holds it"


def test_the_fault_handler_stores_only_store_records():
    # UnitBack marked a unit from any non-packed record, including `UnitHere | n` (the unit is in
    # memory, not in the store). Only a record the store writes (the zero unit, or a store slot +
    # 1) may become the map's place; the others are nowhere.
    service = SERVICE.read_text()
    assert "map->Stored(unit, store_place)" in service, \
        "the fault handler does not store the store's record"
    assert "(store_place & (UnitHere | UnitPacked)) == 0" in service, \
        "the fault handler does not filter the record as UnitMapStore does"
    assert "map->Stored(unit, record);" not in service, \
        "the fault handler stores a record the store does not write"
    # (UnitMapStore, the pack's side, filters the same way.)
    assert "(record & (UnitHere | UnitPacked)) == 0" in service, \
        "UnitMapStore does not filter the store's record"


def test_the_service_checks_the_map_against_a_writer():
    # The header's CPU cases cannot fail if the pack stops taking the slot's lock: marking a CPU
    # struct and storing it always works. The host check runs the pack's map work (UnitsOut and
    # UnitMapStore) with a real slot lock, and a second thread contends for it. The pack sees no
    # writer until it lets the lock go, the writer marks a unit through the same helper UnitBack
    # uses (which refuses a slot it does not have), and the next pack works that unit out.
    service = SERVICE.read_text()
    start = service.index("bool UnitMapLockCheck(")
    body = service[start:service.index('extern "C" int eden_swap_check(', start)]
    assert "TryLockSlot(" in body, "the service case does not contend for the slot's lock"
    assert "UnitsOut(" in body and "UnitMapStore(" in body, \
        "the service case does not run the pack's map work"
    assert "UnitMapMarkWritten(" in body, "the service case does not mark a unit as UnitBack does"
    tail = service[service.index('extern "C" int eden_swap_check(', start):]
    assert "UnitMapLockCheck(" in tail, "the host check does not run the case"
    assert "pack_" + "mutex" in service, "the service does not hold the pack's lock"
    # (The switch's one read is the only EnvOr; the host check may unset it for its own steps.)
    assert service.count('unsetenv("EDEN_SWAP_UNIT_MAP")') == 1, \
        "the host check does not leave the switch off for its own steps"


def test_the_store_format_does_not_change():
    # A unit's record is the store slot + 1, the zero unit, or a packed piece: the map only chooses
    # which units are written, and a store written with the switch on reads with it off.
    header = HEADER.read_text()
    assert "UnitPacked" not in header and "UnitHere" not in header, \
        "the map names a record the store does not write"
    service = SERVICE.read_text()
    assert "map->Stored(unit, store_place)" in service, \
        "the fault handler does not record the store's own slot for a unit"
    assert "Eden::SwapUnitMap::Zero" in service, "a zero unit is not recorded"
    # `eden_swap_check` drives UnitMapStore from the pack's own records and from a hand-made
    # sample, and checks the map keeps the store's number exactly: a store slot + 1 comes back
    # unchanged, a unit of zeroes comes back as Zero, and the record types a store never writes
    # come back as nowhere.
    assert "UnitMapStore(&sample_map, sample, 0xFu);" in service, \
        "the host check does not drive UnitMapStore from a store record"
    assert "sample_map.known[3] == 77" in service, \
        "the host check does not assert the store slot number comes back unchanged"
    assert "sample_map.known[1] == Eden::SwapUnitMap::None" in service, \
        "the host check does not assert a non-store record is filtered out"


def test_a_whole_slot_clears_the_reading_marks():
    # UnpackUnits maps the whole slot PROT_READ | PROT_WRITE and makes it Own (from UnpackSlot).
    # No per-unit reading mark may survive that: a whole slot is not swapped unit by unit, and a
    # later write to one of its units must not fault on a stale mark.
    service = SERVICE.read_text()
    assert re.search(r"state\.reading = 0;[^\n]*UnpackSlot", service), \
        "a slot made whole keeps the reading marks of its units"
    # The fault handler's two whole-slot transitions (all 32 units have memory again) clear them
    # too, when UnpackSlot made the slot whole. A transition whose block could not be got keeps
    # them: the slot stays in units, and its marks are still the map's word on it.
    sites = re.findall(r"if \(state\.here == 0xFFFFFFFFu.*?;", service, re.S)
    assert len(sites) == 2, f"expected two whole-slot transitions, found {len(sites)}"
    for site in sites:
        assert "UnpackSlot" in site and "state.reading = 0" in site, \
            "a whole-slot transition keeps the reading marks of its units: " + " ".join(site.split())


def test_unpack_slot_clears_the_reading_marks_when_it_maps_the_slot_read_write():
    # UnpackSlot's own path (a slot not in units) maps PROT_READ | PROT_WRITE and makes it Own.
    # The per-unit reading marks are the map's, and the map watches no whole slot.
    service = SERVICE.read_text()
    start = service.index(
        "bool UnpackSlot(SparseRange& range, std::size_t slot, std::uint8_t* to, bool for_write = false) noexcept {")
    body = service[start:service.index("\nbool AllZero(", start)]
    assert "if (!clean && unit_slots != nullptr) unit_slots[slot].reading = 0;" in body, \
        "UnpackSlot maps the slot read-write and keeps the per-unit reading marks"


def test_the_idling_branch_clears_the_reading_marks_before_the_units_go():
    # UnitSweep takes every mapping away with one reservation and then idles the slot's units. The
    # clear is in the `reserved == 1` branch, before `state.idle = state.here;`, and it is not
    # behind `state.idle == 0`: it must run whether or not the slot had idle units already.
    service = SERVICE.read_text()
    start = service.index(
        "const int reserved = ReserveOver(reinterpret_cast<void*>(SlotAddress(range, slot)), SparseSlot, SparseSlot);")
    stop = service.index("state.idle = state.here;", start)
    branch = service[start:stop]
    assert "state.reading = 0;" in branch, \
        "the idling branch keeps reading marks against a torn-down mapping"
    guard = branch.find("if (state.idle == 0) {")
    assert guard == -1 or branch.index("state.reading = 0;") < guard, \
        "the reading marks are cleared only when the slot had no idle unit"


def test_the_time_line_names_the_switch_state():
    # An operator comparing two logs of AC 5 tells them apart by unit_map_on, since both counts are
    # 0 when the switch is off.
    service = SERVICE.read_text()
    assert "unit_map_on=%d" in service, "the EDEN_SWAP_TIME line has no unit_map_on"
    assert "swap_unit_map_on ? 1 : 0" in service, "unit_map_on does not name the switch's state"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-q"]))
