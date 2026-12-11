#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the swap's second in-RAM hash (src/swap_verify.h), issue #9.

A slot that the swap verified this session keeps a second hash in RAM. A unit that matches the slot
on both hashes is equal to it, and no compare read of store.bin is made. The header holds the pure
parts: the second hash and the rule that decides when a read can be skipped. It has no console, no
guest and no store, so this test compiles it on the host and runs it.

The expected second-hash values come from an independent Python computation of the same function,
not from the header. The test also reads the source: the header includes only standard headers, the
service reads EDEN_SWAP_SECOND_HASH once and leaves it off by default, the second hash never reaches
a write, and the EDEN_SWAP_TIME line gains one field at its end and renames none.
"""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "src" / "swap_verify.h"
SERVICE = ROOT / "src" / "guest_memory_service.inc"
MEMORY_PAGES = ROOT / "src" / "memory_pages.cpp"

# The EDEN_SWAP_TIME fields before this issue, in the order the service prints them.
TIME_FIELDS_BEFORE = [
    "data_write_ms", "data_writes", "index_write_ms", "index_writes", "compress_hash_ms",
    "compress_hashes", "compare_read_ms", "compare_reads", "total_ms", "end_target", "end_budget",
    "end_waiter", "end_room", "end_none_idle", "pack_wait_max_us", "end_yield", "hash_ms", "hashes",
    "resolve_hits", "resolve_absent", "data_slots", "data_slots_failed", "queue_waits",
    "queue_wait_ms", "queue_wait_max_us", "memo_compress_skips", "memo_hash_skips", "memo_find_skips",
    "memo_stale", "memo_pack_defers", "memo_pack_late", "recover_deadline_cuts", "recover_lock_cuts",
    "recover_try_timeouts", "pack_hold_max_us", "pack_hold_p99_us", "plan_slots", "plan_hit_units",
    "plan_new_units", "hash_bytes", "found_bytes", "append_bytes", "zero_bytes", "fsyncs", "write_calls",
    "frame_pack_wait_ms", "frame_fault_read_ms", "frame_alloc_wait_ms", "denied_rate", "denied_bytes",
    "denied_wait_ms",
]

PROGRAM = r'''
#include "swap_verify.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

using Eden::SwapVerify::SameWithoutRead;
using Eden::SwapVerify::SecondHash;

static constexpr std::size_t Unit = 64 * 1024;

static int ZeroCase() {
    const std::vector<std::uint8_t> bytes(Unit, 0);
    if (SecondHash(bytes.data(), Unit) != 0x65ae76a46ab9884ull) return 1;
    std::puts("zeros ok");
    return 0;
}

static int PatternCase() {
    std::vector<std::uint8_t> bytes(Unit);
    for (std::size_t i = 0; i < Unit; ++i) bytes[i] = static_cast<std::uint8_t>(i & 0xFF);
    if (SecondHash(bytes.data(), Unit) != 0xcf82eb25a11f92a2ull) return 1;
    std::puts("pattern ok");
    return 0;
}

static int LastByteCase() {
    std::vector<std::uint8_t> bytes(Unit, 0);
    bytes[Unit - 1] = 1;
    if (SecondHash(bytes.data(), Unit) != 0x65ae76a6d2b9884ull) return 1;
    std::puts("last byte ok");
    return 0;
}

static int SkipCase() {
    if (!SameWithoutRead(true, 0x1234u, 0x1234u)) return 1;
    std::puts("skip ok");
    return 0;
}

static int UnverifiedCase() {
    if (SameWithoutRead(false, 0x1234u, 0x1234u)) return 1;
    std::puts("unverified ok");
    return 0;
}

static int MismatchCase() {
    if (SameWithoutRead(true, 0x1234u, 0x1235u)) return 1;
    std::puts("mismatch ok");
    return 0;
}

int main() {
    int failed = 0;
    failed += ZeroCase();
    failed += PatternCase();
    failed += LastByteCase();
    failed += SkipCase();
    failed += UnverifiedCase();
    failed += MismatchCase();
    if (failed != 0) {
        std::printf("failed %d\n", failed);
        return 1;
    }
    std::puts("second hash ok");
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
    with tempfile.TemporaryDirectory(prefix="eden-swap-verify-") as work:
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


def test_the_second_hash_of_zeroes_is_the_independent_value(check):
    _ok(check, "zeros ok")


def test_the_second_hash_of_a_pattern_is_the_independent_value(check):
    _ok(check, "pattern ok")


def test_the_second_hash_sees_one_changed_byte(check):
    _ok(check, "last byte ok")


def test_a_verified_slot_matched_on_both_hashes_needs_no_read(check):
    _ok(check, "skip ok")


def test_an_unverified_slot_still_needs_a_read(check):
    _ok(check, "unverified ok")


def test_a_verified_slot_whose_second_hash_differs_needs_a_read(check):
    _ok(check, "mismatch ok")


def test_the_header_includes_only_standard_headers():
    text = HEADER.read_text()
    includes = {line.split("<", 1)[1].rstrip(">\n") for line in text.splitlines()
                if line.startswith("#include")}
    assert includes <= {"cstddef", "cstdint", "cstring"}, includes
    for word in ("pack_mutex", "pwrite", "pread", "mprotect", "LZ4", "zstd", "ZSTD", "fopen"):
        assert word not in text, f"the second hash names {word}"


def test_the_switch_is_read_once_and_off_by_default():
    service = SERVICE.read_text()
    assert service.count('EnvOr("EDEN_SWAP_SECOND_HASH", 0)') == 1, \
        "EDEN_SWAP_SECOND_HASH is not read exactly once"
    assert "swap_second_hash_on = EnvOr(\"EDEN_SWAP_SECOND_HASH\", 0) != 0;" in service, \
        "EDEN_SWAP_SECOND_HASH is not read once, off by default"


def test_the_lookup_takes_its_skip_from_the_header():
    service = SERVICE.read_text()
    assert "Eden::SwapVerify::SameWithoutRead(" in service, "the lookup does not use the skip rule"
    assert "Eden::SwapVerify::SecondHash(" in service, "the lookup does not compute the second hash"
    assert not re.search(r"(?<!Eden::)SwapVerify::", service), "a SwapVerify name is not qualified"
    assert '#include "swap_verify.h"' in MEMORY_PAGES.read_text(), "the service does not include the header"


def test_the_second_hash_never_reaches_a_write():
    for line in SERVICE.read_text().splitlines():
        if re.search(r"SwapWriteAt\(|pwrite\(|write\(", line):
            assert not re.search(r"second|verified", line, re.IGNORECASE), line.strip()


def test_the_timer_line_appends_its_fields_at_its_end_and_renames_none():
    text = SERVICE.read_text()
    start = text.index('"EDEN_SWAP_TIME %s ')
    end = text.index('\\n",', start)
    names = re.findall(r"([a-z][a-z0-9_]*)=%", text[start:end])
    assert names[:len(TIME_FIELDS_BEFORE)] == TIME_FIELDS_BEFORE, names
    assert names[len(TIME_FIELDS_BEFORE):] == ["second_hash_skips", "hit_victims", "cold_victims",
                                              "unit_map_reused", "unit_map_written", "unit_map_on",
                                              "unit_map_stale"], names
    call = text[text.index('\\n",', start):text.index("if (time_length", start)]
    assert text[start:end].count("%llu") + text[start:end].count("%s") == 1 + call.count("(unsigned long long)"), \
        "the format string and the argument list differ in length"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-q"]))
