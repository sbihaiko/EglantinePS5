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
every unit is due: that is the base path the service keeps when EDEN_SWAP_UNIT_MAP is unset. The
host check (`eden_swap_check`) drives the same window at the service's own seam, a second thread
that takes `pack_mutex` between the pack's lookup and its store.

The test also reads the source: the header includes only standard headers, the service reads
EDEN_SWAP_UNIT_MAP once and leaves it off by default, the pack passes the map to UnitsOut, and the
fault handler marks the unit a write reaches. It checks that the pack and the fault handler hold
the slot's lock around the map, that the map's slot count is published with its pointer, and that a
place the store no longer holds is dropped and counted. The swap store's on-disk format does not
change: a unit's record is still the store slot + 1, the zero unit, or a packed piece, so a store
written with the switch on reads with the switch off.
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

// The store's first slot has record 1 (the slot + 1). The zero unit has a value of its own: a
// place of 1 must not be read as a unit of zeroes, or the pack would drop the store's first unit.
static int FirstSlotCase() {
    Map map;
    map.on = true;
    map.Stored(0, 1); // (the store slot 0, + 1)
    std::uint32_t place = 0;
    if (!map.Reuse(0, &place) || place != 1) {
        std::fprintf(stderr, "first slot: a place of 1 is not the store's first slot\n");
        return 1;
    }
    if (Zero == 1) {
        std::fprintf(stderr, "first slot: the zero unit is 1, the store's first slot's record\n");
        return 2;
    }
    std::puts("first slot ok");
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
    failed += FirstSlotCase();
    failed += PlaceCase();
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


def test_the_zero_unit_does_not_hide_the_stores_first_slot(check):
    _ok(check, "first slot ok")


def test_a_zero_unit_and_an_unknown_unit(check):
    _ok(check, "place ok")


def test_clearing_the_map_makes_every_unit_due(check):
    _ok(check, "clear ok")


def test_a_unit_keeps_the_store_slot_number_exactly(check):
    _ok(check, "exact ok")


def test_the_switch_off_keeps_the_base_path(check):
    _ok(check, "switch off ok")


def test_a_unit_past_the_slot_does_not_touch_the_map(check):
    _ok(check, "bounds ok")


def _body(text, header):
    """The definition that begins with `header` (the last one: a forward declaration comes first),
    to its own closing brace in the first column."""
    start = text.rindex(header)
    return text[start:text.index("\n}\n", start)]


def test_the_header_includes_only_standard_headers():
    text = HEADER.read_text()
    includes = {line.split("<", 1)[1].rstrip(">\n") for line in text.splitlines()
                if line.startswith("#include")}
    assert includes == {"cstddef", "cstdint"}, includes
    for word in ("pack_mutex", "pwrite", "pread", "mprotect", "LZ4", "zstd", "ZSTD", "fopen"):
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
    # PackPass fills every map and then publishes the table; UnitMapFor reads it, so a reader on
    # another thread never sees an `on == false` map. Both sides are seq_cst: the reclaim that
    # frees a replaced table checks the reader count, and the whole proof needs the pointer store,
    # the count and the check in one total order (see test_a_replaced_table_is_freed_once_no_reader_holds_it).
    service = SERVICE.read_text()
    assert "unit_map.store(table, std::memory_order_seq_cst);" in service, \
        "the map's pointer is not published in the order the reader count needs"
    assert "unit_map.load(std::memory_order_seq_cst)" in service, \
        "the map's pointer is not read in the order the reader count needs"
    make = _body(service, "bool UnitMapMake(std::size_t slots)")
    fill = make.index("maps[i].on = true;")
    publish = make.index("unit_map.store(table, std::memory_order_seq_cst);")
    assert fill < publish, "the pointer is published before the maps are filled"


def test_a_later_pass_with_more_slots_makes_a_table_that_holds_them():
    # A pass names the slots of its own range. A later range with more slots used to find a map
    # table sized for the first one: UnitMapFor answered null for the extra slots and worked them
    # out with no note, while the count another thread read said otherwise. The count now travels
    # with the pointer, and a pass with more slots publishes a larger table.
    service = SERVICE.read_text()
    assert "struct UnitMapTable" in service, "the map's slot count is not published with its pointer"
    assert "slot >= table->slots" in service, "UnitMapFor bounds the slot by a count published apart"
    pack = _body(service, "void PackPass(SparseRange& range")
    assert "slots > current->slots" in pack, "a pass with more slots keeps the smaller table"


def test_a_place_the_store_no_longer_holds_is_not_reused():
    # A place is only as good as the store that gave it. The store starts over and copies its hot
    # slots into new numbers; a place past what the store holds now is dead. UnitsOut compares
    # every place it would reuse with swap_count, and the store's own changes stamp an epoch that
    # drops the maps that saw the old numbers.
    service = SERVICE.read_text()
    out = _body(service, "std::size_t UnitsOut(")
    assert "place > swap_count" in out, "UnitsOut reuses a place past what the store holds"
    assert "swap_map_stale" in service, "a place that went dead is not counted"
    assert "swap_map_stale.fetch_add(1" in service, "a stale map is not counted"
    assert "if (map->epoch != epoch) UnitMapRestart(map, epoch);" in service, \
        "a map stamped with an older store is kept"
    start = _body(service, "bool SwapStart()")
    assert "swap_map_epoch.fetch_add(1" in start, "the store's own start leaves the maps' epochs as they were"
    store = _body(service, "bool UnitMapStore(Eden::SwapUnitMap::Map* map")
    assert "map->epoch == epoch" in store, "UnitMapStore records a pack from a store its caller did not plan against"


def test_the_map_is_read_and_marked_under_the_slot_lock():
    # AC 4, at the service's own seam: the pack takes the slot's lock before it reads the map
    # (PackSlot -> PackSlotUnits, and UnitSweep -> UnitsEvict), and the fault handler takes it
    # before UnitBack marks a unit. Any other order could lose a guest's write. The host check
    # proves the rule at runtime too: a second thread holds pack_mutex (the check's stand-in for
    # the slot's lock) while it marks the unit, and the checking thread's try_lock fails until
    # that writer lets the lock go.
    service = SERVICE.read_text()
    pack = _body(service, "bool PackSlot(SparseRange& range")
    assert pack.index("if (!TryLockSlot(range, slot)) return false;") < \
        pack.index("PackSlotUnits(range, slot, swap)"), "the pack reads the map with the slot unlocked"
    assert service.count("PackSlotUnits(range, slot, swap)") == 1
    sweep = _body(service, "std::size_t UnitSweep(")
    assert sweep.index("if (!TryLockSlot(range, slot)) continue;") < \
        sweep.index("UnitsEvict(slot, writes, &blocks)") < \
        sweep.index("UnlockSlot(range, slot, found);"), "the sweep works a slot's map with its lock"
    fault = _body(service, "bool HandleGuestWriteFault(void* fault, int write)")
    assert fault.index("const bool waited = LockSlot(*range, slot, true);") < \
        fault.index("done = UnitBack(*range, slot, address") < \
        fault.index("UnlockSlot(*range, slot, ok ? to : state);"), "the fault handler marks a unit unlocked"
    back = _body(service, "bool UnitBack(SparseRange& range")
    assert "map->Written(unit);" in back and "map->Stored(unit," in back
    # The map read and the map mark, inside the locked regions the two paths hold: UnitBack's
    # Written is called between the fault handler's LockSlot and its UnlockSlot, and the map
    # lookup that UnitsOut answers Reuse from is taken in PackSlotUnits, before its UnlockSlot.
    lock_call = fault.index("const bool waited = LockSlot(*range, slot, true);")
    mark_call = fault.index("done = UnitBack(*range, slot, address")
    unlock_call = fault.index("UnlockSlot(*range, slot, ok ? to : state);")
    assert lock_call < mark_call < unlock_call, \
        "the fault handler does not mark a unit between LockSlot and UnlockSlot"
    units = _body(service, "bool PackSlotUnits(SparseRange& range")
    assert units.index("UnitMapFor(slot)") < units.index("UnitsOut(") < \
        units.index("UnlockSlot(range, slot, SlotPacked)"), \
        "PackSlotUnits works its units outside the slot's locked region"
    out = _body(service, "std::size_t UnitsOut(")
    assert "map->Reuse(unit, &place)" in out, "UnitsOut does not take the map's place inside PackSlotUnits"
    # The runtime proof, in the host check: the second thread keeps pack_mutex while it marks the
    # unit, and the checking thread's try_lock fails, so the mark is inside the pack's own lock.
    check = _body(service, 'extern "C" int eden_swap_check(const char* folder)')
    assert "expect(!pack_mutex.try_lock());" in check, \
        "the host check has no runtime proof that the mark is inside the pack's lock"
    assert "release_writer.store(true" in check, "the host check never lets its writer go"
    assert "std::this_thread::yield()" in check, "the host check does not wait for its writer"


def test_unit_back_records_only_a_record_the_store_writes():
    # A record of "here in memory" (UnitHere | index) or "in the slot's piece" (UnitPacked | index)
    # is not a place in the store. UnitBack must take exactly what UnitMapStore takes, or a pack
    # would later hand the store a record it never wrote.
    service = SERVICE.read_text()
    back = _body(service, "bool UnitBack(SparseRange& range")
    assert "record == UnitZero || (record != 0 && (record & (UnitHere | UnitPacked)) == 0)" in back, \
        "UnitBack marks a unit with a record the store does not write"
    assert "map->Stored(unit, Eden::SwapUnitMap::None)" in back, \
        "UnitBack keeps the map's old place for a record the store does not write"


def test_the_host_check_drives_the_map_from_a_second_thread_under_pack_mutex():
    # The race of AC 4 at the service's seam: eden_swap_check runs the pack's lookup and its store
    # under pack_mutex, with a writer on another thread that takes the same lock between them, and
    # asserts the pack left the unit due. The check compiles for the host only; the gate builds the
    # console path, where the same window is the slot's lock.
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    assert "std::thread" in check, "the host check has no write on a second thread"
    assert "const std::lock_guard lock{pack_mutex};" in check, "the host case takes no pack_mutex"
    assert "UnitMapMake(" in check, "the host case does not publish a map table"
    assert "map->Reuse(7, &place)" in check and "map->Due(7)" in check, \
        "the host case does not drive the pack's lookup and leave the unit due"
    assert "swap_map_stale.load()" in check, "the host case does not prove a dead place is dropped"


def test_a_replaced_table_is_freed_once_no_reader_holds_it():
    # A pass whose range has more slots publishes a larger table and replaces the one there. A
    # fault handler may hold the old table while it waits for its slot, so the table is freed only
    # when no reader is counted: a reader shows itself before it reads the table and leaves when it
    # is done with the map. The reader that leaves last does not free the table itself, because a
    # fault handler must not free memory: it marks a reclaim as due, and the next holder of
    # pack_mutex frees it. The service's stop frees every table left, once.
    service = SERVICE.read_text()
    assert "unit_map_readers.fetch_add(1" in service, "a map reader is not counted"
    assert "unit_map_readers.fetch_sub(1" in service, "a map reader is never released"
    assert "struct UnitMapScope" in service, "a map taken from UnitMapFor is not released at its scope"
    assert "unit_map_reclaim_due" in service, "the last reader cannot mark a reclaim"
    leave = re.search(r"^void UnitMapLeave\(\) noexcept \{.*?^}\s*$", service, re.S | re.M)
    assert leave is not None, "UnitMapLeave is not a definition this test can read"
    assert "unit_map_reclaim_due.store(true" in leave.group(0), \
        "the reader that leaves last frees the table itself or marks no reclaim"
    assert "UnitMapReclaim" not in leave.group(0), \
        "a fault handler would free memory in its own context"
    reclaim = _body(service, "void UnitMapReclaim()")
    assert "unit_map_readers.load" in reclaim, "the reclaim frees a table a reader may still hold"
    assert "UnitMapRetiredDrop();" in reclaim, "the reclaim frees no replaced table"
    assert service.count("delete[] unit_map_retired->maps") == 1, \
        "a retired table is freed in more than one place, or not at all"
    make = _body(service, "bool UnitMapMake(std::size_t slots)")
    assert "UnitMapReclaim();" in make, "a replacement never frees the table it replaced"
    pack = _body(service, "void PackPass(SparseRange& range")
    assert "UnitMapReclaim();" in pack, "a pass never frees a table whose reader has left"
    reset = _body(service, "void SwapCheckReset()")
    assert "UnitMapReclaim();" in reset, "the host check's reset does not free a replaced table"
    free = _body(service, "void UnitMapFree()")
    assert "unit_map.exchange(nullptr" in free, "the free does not drop the current table"
    assert "UnitMapRetiredDrop();" in free, "the free leaves the retired chain allocated"
    scan = _body(service, "void ScanPass(SparseRange& range)")
    assert "UnitMapReclaim();" in scan, "a scan pass never frees a table whose reader has left"
    check = _body(service, 'extern "C" int eden_swap_check(const char* folder)')
    assert "UnitMapReclaim();" in check, "the host check never reclaims a replaced table"
    assert "unit_map_tables_freed.load()" in check, "the host check cannot see a freed table"


def test_the_doc_says_when_a_replaced_table_is_freed():
    # The doc's prose must match the code: a fault handler only marks a reclaim, and the next
    # holder of pack_mutex frees the table. The service's stop frees every table left, once.
    doc = (ROOT / "docs" / "GUEST-MEMORY-SWAP.md").read_text()
    assert "unit_map_reclaim_due" in doc, "the doc does not name the reclaim a fault handler marks"
    assert "must not free" in doc, "the doc does not say why a fault handler marks a reclaim"
    assert "frees every table left" in doc, "the doc does not say when the service's stop frees the tables"


def test_a_pack_abandons_its_places_when_the_store_starts_over_mid_plan():
    # UnitMapFor stamps the store's epoch on the map, and the pack reads that epoch once, before
    # it plans the slot's units. A store that starts over after the read leaves every place the
    # map holds naming bytes that are gone: UnitMapAbandon drops the map and counts those places
    # (unit_map_stale), and the pack abandons what it planned. UnitMapStore records nothing when
    # the same value no longer names the store.
    service = SERVICE.read_text()
    abandon = _body(service, "bool UnitMapAbandon(")
    assert "UnitMapRestart(map, current);" in abandon, "the abandon path does not drop the map"
    units = _body(service, "bool PackSlotUnits(SparseRange& range")
    assert "UnitMapAbandon(map, map_epoch)" in units, "PackSlotUnits keeps records planned against another store"
    assert "return leave();" in units.split("UnitMapAbandon(map, map_epoch)", 1)[1][:200], \
        "PackSlotUnits does not abandon the slot on an epoch change"
    evict = _body(service, "std::size_t UnitsEvict(")
    assert "UnitMapAbandon(map, map_epoch)" in evict, "UnitsEvict records units of another store's epoch"
    store = _body(service, "bool UnitMapStore(")
    assert "return false;" in store, "UnitMapStore hides a map of another epoch"
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    assert "UnitMapAbandon(map, planned)" in check, "the host check does not drive the abandon path"
    assert "swap_map_stale.load() == stale_before + 1" in check, \
        "the host check does not prove the abandon path counts the places it dropped"


def test_a_pack_reads_the_store_epoch_once_for_the_plan_and_the_record():
    # The guard that keeps a place of another store out of a record and that record's check must
    # compare one value, the epoch the pack read before UnitsOut planned the units. UnitsOut must
    # not read the store's epoch again for each unit, or a store that starts over mid-plan gives
    # the same pack places of two stores.
    service = SERVICE.read_text()
    out = _body(service, "std::size_t UnitsOut(")
    assert "swap_map_epoch.load(" not in out, "UnitsOut reads the store's epoch again for each unit"
    assert "map->epoch == map_epoch" in out, "UnitsOut does not compare the map with the caller's value"
    units = _body(service, "bool PackSlotUnits(SparseRange& range")
    read = units.index("const std::uint32_t map_epoch = swap_map_epoch.load(")
    assert read < units.index("UnitsOut("), "PackSlotUnits plans the units before it reads the epoch"
    assert "if (!UnitMapStore(map, swap_units + slot * SwapUnits, 0xFFFFFFFFu, map_epoch))" in units, \
        "PackSlotUnits records the units with another epoch, or hides a false return"
    evict = _body(service, "std::size_t UnitsEvict(")
    assert "const std::uint32_t map_epoch = swap_map_epoch.load(" in evict, \
        "UnitsEvict records units without one epoch read before the plan"
    assert "if (!UnitMapStore(map, records, going, map_epoch))" in evict, \
        "UnitsEvict records the units with another epoch, or hides a false return"
    store = _body(service, "bool UnitMapStore(")
    assert "std::uint32_t epoch) noexcept" in store, "UnitMapStore does not take the pack's epoch"
    assert "map->epoch == epoch" in store, "UnitMapStore does not compare the map with the pack's epoch"


def test_the_host_check_relocks_pack_mutex_only_when_it_does_not_hold_it():
    # The check drops pack_mutex for the second-thread cases. It must not relock a lock it still
    # holds: a later change that unlocks conditionally would double-lock pack_mutex and hang.
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    assert "if (!pack_lock.owns_lock()) pack_lock.lock();" in check, \
        "the host check relocks pack_mutex without checking that it holds it"
    assert "expect(pack_lock.owns_lock());" in check, \
        "the host check does not prove the lock is held after the relock"


def test_a_restarted_map_has_no_dirty_bits_and_no_known_places():
    # UnitMapRestart drops what a map knew of another store. Clear() must reset the dirty bits as
    # well as the places: a unit marked written by the last store must be due for the new one.
    header = HEADER.read_text()
    clear = header[header.index("void Clear()"):]
    clear = clear[:clear.index("\n    }")]
    assert "dirty = 0;" in clear, "Clear() keeps the dirty bits"
    assert "place = None;" in clear, "Clear() keeps the places"
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    assert "map->dirty == 0" in check, "the host check does not prove a restarted map has no dirty bit"
    assert "DueMask() == 0xFFFFFFFFu" in check, "the host check does not prove every unit is due after a restart"


def test_the_host_check_drives_a_store_that_starts_over_mid_plan():
    # The store's epoch changes between the map's lookup and its store. The check starts it over by
    # hand, and proves the map path neither reuses the old place nor records it.
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    assert "swap_map_epoch.fetch_add(1" in check, "the host check never starts the store over mid-plan"
    assert "!UnitMapStore(" in check, "the host check does not prove UnitMapStore drops another epoch"


def test_the_host_check_frees_the_map_under_pack_mutex():
    # UnitMapFree's contract is that the caller holds the only lock a table is made under: the
    # service's stop, or the host check's pack_mutex. The check drops pack_mutex for the
    # second-thread case, so it takes it again before the reset and the free.
    check = _body(SERVICE.read_text(), 'extern "C" int eden_swap_check(const char* folder)')
    unlock = check.index("pack_lock.unlock();")
    relock = check.index("pack_lock.lock();", unlock)
    reset = check.rindex("SwapCheckReset();")
    free = check.rindex("UnitMapFree();")
    assert unlock < relock < reset < free, \
        "SwapCheckReset and UnitMapFree run after the check drops pack_mutex"


def test_the_store_format_does_not_change():
    # A unit's record is the store slot + 1, the zero unit, or a packed piece: the map only chooses
    # which units are written, and a store written with the switch on reads with it off.
    header = HEADER.read_text()
    assert "UnitPacked" not in header and "UnitHere" not in header, \
        "the map names a record the store does not write"
    service = SERVICE.read_text()
    assert "map->Stored(unit, record)" in service, \
        "the fault handler does not record the store's own slot for a unit"
    assert "Eden::SwapUnitMap::Zero" in service, "a zero unit is not recorded"
    # `eden_swap_check` drives UnitMapStore from the pack's own records and from a hand-made
    # sample, and checks the map keeps the store's number exactly: a store slot + 1 comes back
    # unchanged, a unit of zeroes comes back as Zero, and the record types a store never writes
    # come back as nowhere.
    assert "UnitMapStore(&sample_map, sample, 0xFu, map_epoch);" in service, \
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
    # 0 when the switch is off. unit_map_stale is the third count: places the map dropped because
    # the store no longer held them, so the pack worked those units out again.
    service = SERVICE.read_text()
    assert "unit_map_on=%d" in service, "the EDEN_SWAP_TIME line has no unit_map_on"
    assert "swap_unit_map_on ? 1 : 0" in service, "unit_map_on does not name the switch's state"
    assert "unit_map_stale=%llu" in service, "the EDEN_SWAP_TIME line has no unit_map_stale"
    assert "swap_map_stale.load(" in service, "unit_map_stale does not read the stale count"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-q"]))
