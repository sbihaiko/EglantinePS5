#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the pure swap planner (src/swap_plan.h), issue #25.

The planner takes a slot table and returns a write plan: the victim, the store's offset for its new
units, and each unit's place. It has no console, no guest and no swap store, so this test compiles
it on its own with the host's C++ compiler and runs it. The cases are a slot whose units hit the
store, a slot with new units and an empty store (AC 2), beside the victim choice and a twin unit.

The test also reads the source: the planner includes nothing but <cstddef> and <cstdint> (AC 1 and
AC 3), and the service reads EDEN_SWAP_PLAN once and takes the plan from it (AC 1 and AC 4).
"""
import os
import pathlib
import shutil
import subprocess
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "swap_plan.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"

PROGRAM = r'''
#include "swap_plan.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>

using Eden::SwapPlan::Plan;
using Eden::SwapPlan::SlotEntry;
using Eden::SwapPlan::SlotTable;
using Eden::SwapPlan::Unit;
using Eden::SwapPlan::Units;
using Eden::SwapPlan::WritePlan;
using Eden::SwapPlan::Zero;

static SlotEntry All(Unit kind) {
    SlotEntry slot;
    slot.may_swap = true;
    for (std::size_t unit = 0; unit < Units; ++unit) slot.unit[unit].units = kind;
    return slot;
}

// A slot whose every unit the store holds: the plan writes nothing and names each unit's slot.
static int HitCase() {
    SlotEntry slot = All(Unit::Hit);
    for (std::size_t unit = 0; unit < Units; ++unit)
        slot.unit[unit].store_slot = static_cast<std::uint32_t>(100 + unit);
    const SlotTable table{&slot, 1};
    const WritePlan plan = Plan(table, 0);
    if (plan.empty() || plan.victim != 0) return 1;
    if (plan.new_units != 0 || plan.hits != Units) return 2;
    if (plan.offset != 0) return 3; // (no new unit: no offset reserved)
    for (std::size_t unit = 0; unit < Units; ++unit)
        if (plan.units[unit] != static_cast<std::uint32_t>(100 + unit)) return 4;
    std::puts("hit ok");
    return 0;
}

// A slot with new units: they take the store's next slots, in unit order, from the offset.
static int NewCase() {
    SlotEntry slot = All(Unit::Hit);
    for (std::size_t unit = 0; unit < Units; ++unit)
        slot.unit[unit].store_slot = static_cast<std::uint32_t>(unit + 1);
    slot.unit[3] = {Unit::New, 0};
    slot.unit[7] = {Unit::New, 0};
    const SlotTable table{&slot, 1};
    const WritePlan plan = Plan(table, 500);
    if (plan.empty() || plan.new_units != 2 || plan.hits != 30) return 1;
    if (plan.offset != 500) return 2;
    if (plan.units[3] != 501 || plan.units[7] != 502) return 3;
    if (plan.units[0] != 1) return 4;
    std::puts("new ok");
    return 0;
}

// An empty store: no unit hits, two units are zeroes, and the other 30 are new from slot 0.
static int EmptyCase() {
    SlotEntry slot = All(Unit::New);
    slot.unit[0] = {Unit::Zero, 0};
    slot.unit[31] = {Unit::Zero, 0};
    const SlotTable table{&slot, 1};
    const WritePlan plan = Plan(table, 0);
    if (plan.new_units != 30) return 1;
    if (plan.offset != 0) return 2;
    if (plan.units[0] != Zero || plan.units[31] != Zero) return 3;
    if (plan.units[1] != 1 || plan.units[30] != 30) return 4;
    std::puts("empty ok");
    return 0;
}

// The victim is the slot that saves the most writes; a slot that may not go is skipped.
static int VictimCase() {
    SlotEntry slots[3];
    slots[0] = All(Unit::New);
    slots[1] = All(Unit::Hit);
    for (std::size_t unit = 0; unit < Units; ++unit) slots[1].unit[unit].store_slot = 7;
    slots[2] = All(Unit::Hit);
    slots[2].may_swap = false;
    const SlotTable table{slots, 3};
    const WritePlan plan = Plan(table, 0);
    if (plan.empty() || plan.victim != 1) return 1;
    std::puts("victim ok");
    return 0;
}

// Unit 9 repeats unit 4: it takes unit 4's slot, and only one unit is new.
static int TwinCase() {
    SlotEntry slot = All(Unit::Zero);
    slot.unit[4] = {Unit::New, 0};
    slot.unit[9] = {Unit::Twin, 4};
    const SlotTable table{&slot, 1};
    const WritePlan plan = Plan(table, 20);
    if (plan.new_units != 1) return 1;
    if (plan.units[4] != 21 || plan.units[9] != 21) return 2;
    std::puts("twin ok");
    return 0;
}

// The write calls of a plan: one for a slot's new units however they are scattered, none without.
static int WritesCase() {
    SlotEntry scattered = All(Unit::Hit);
    for (std::size_t unit = 0; unit < Units; ++unit)
        scattered.unit[unit].store_slot = static_cast<std::uint32_t>(unit + 1);
    scattered.unit[2] = {Unit::New, 0};
    scattered.unit[19] = {Unit::New, 0};
    scattered.unit[30] = {Unit::New, 0};
    const SlotTable table{&scattered, 1};
    if (Plan(table, 40).writes != 1) return 1;
    SlotEntry hits = All(Unit::Hit);
    for (std::size_t unit = 0; unit < Units; ++unit)
        hits.unit[unit].store_slot = static_cast<std::uint32_t>(unit + 1);
    const SlotTable none{&hits, 1};
    if (Plan(none, 40).writes != 0) return 2;
    std::puts("writes ok");
    return 0;
}

int main() {
    int failed = 0;
    failed += HitCase();
    failed += NewCase();
    failed += EmptyCase();
    failed += VictimCase();
    failed += TwinCase();
    failed += WritesCase();
    if (failed != 0) {
        std::printf("failed %d\n", failed);
        return 1;
    }
    std::puts("planner ok");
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
    with tempfile.TemporaryDirectory(prefix="eden-swap-plan-") as work:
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


def test_a_slot_whose_units_hit_the_store(check):
    _ok(check, "hit ok")


def test_a_slot_with_new_units(check):
    _ok(check, "new ok")


def test_an_empty_store(check):
    _ok(check, "empty ok")


def test_the_victim_is_the_slot_that_saves_the_most_writes(check):
    _ok(check, "victim ok")


def test_a_twin_takes_its_earlier_unit_s_slot(check):
    _ok(check, "twin ok")


def test_a_slot_writes_its_new_units_in_one_call(check):
    _ok(check, "writes ok")


def test_the_swap_out_appends_its_new_units_once():
    service = SERVICE.read_text()
    start = service.index("bool SwapOutSlot(std::uintptr_t at")
    body = service[start:service.index("// A slot's 2 MiB from the store", start)]
    assert body.count("SwapAppend(swap_gather") == 1, \
        "SwapOutSlot appends its new units in more than one call"
    assert "swap_plan_writes.fetch_add(plan.writes" in service, \
        "the plan's write calls are not counted (EDEN_SWAP_TIME plan_writes)"


def test_the_planner_is_pure():
    text = HEADER.read_text()
    includes = {line.split("<", 1)[1].rstrip(">\n") for line in text.splitlines()
                if line.startswith("#include")}
    assert includes == {"cstddef", "cstdint"}, includes
    for word in ("pack_mutex", "pwrite", "pread", "mprotect", "LZ4", "zstd", "ZSTD"):
        assert word not in text, f"the planner names {word}"


def test_the_service_takes_its_plan_from_the_planner():
    service = SERVICE.read_text()
    assert service.count('EnvOr("EDEN_SWAP_PLAN", 0)') == 1, \
        "EDEN_SWAP_PLAN is not read exactly once"
    assert "swap_plan_on = EnvOr(\"EDEN_SWAP_PLAN\", 0) != 0;" in service, \
        "EDEN_SWAP_PLAN is not read once, off by default"
    assert "Eden::SwapPlan::Plan(" in service, "the swap-out does not take the planner's plan"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-q"]))
