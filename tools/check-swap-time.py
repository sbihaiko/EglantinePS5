#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the EDEN_SWAP_TIME lines of a pulled session log.

The guest memory service prints one `EDEN_SWAP now` line every 20 s, and with
EDEN_SWAP_TIMERS=1 one `EDEN_SWAP_TIME now` line next to it. The time line splits the swap work into
data writes, index writes, compression and hash, and compare reads, and counts why each keeper call
ended. This check reads a stderr.log pulled from the console and fails when:

  - an `EDEN_SWAP now` line has no `EDEN_SWAP_TIME` line,
  - a `EDEN_SWAP_TIME` line is malformed (a field missing, repeated, or not a count in ms),
  - the four stage times differ from their total by more than 5%,
  - only some of the four memo fields are there (a line has all of them or none),
  - `memo_stale` is not 0,
  - only some of the three recover fields are there (a line has all of them or none),
  - only one of the two pack fields is there, or `memo_pack_late` is more than `memo_pack_defers`,
  - only some of the two hold fields are there, or `pack_hold_p99_us` is more than
    `pack_hold_max_us`,
  - only some of the three plan fields are there,
  - only some of the three unit-map fields are there, a unit-map count is not 0 with
    `unit_map_on=0`, or `unit_map_on` is not 0 or 1, or
  - only some of the twelve new fields are there (a line has all of them or none), or
  - `hash_bytes` is not `found_bytes` + `append_bytes` + `zero_bytes`, or
  - a byte counter (`hash_bytes`, `found_bytes`, `append_bytes`, `zero_bytes`) is less than on the
    line before, since the byte counters only grow,
  - only one of `copy_bytes` and `copy_ms` is on a copy line, or `copy_bytes` is not `copied` units
    of 64 KiB, or
  - only one of `hash_hit_pct` and `store_growth_mib` is on an `EDEN_SWAP now` line, or
    `hash_hit_pct` is more than 100.

The copy and store fields come with their own switches: `copy_bytes` and `copy_ms` with
`EDEN_SWAP_COPY_REPORT=1`, on a `copied` line; `hash_hit_pct` and `store_growth_mib` with
`EDEN_SWAP_HIT_REPORT=1`, on the `EDEN_SWAP now` line. A log without them passes.

The total is the sum of data write, index write, compression and hash, and compare read. The
`pack_wait_max_us` field is reported on its own and is not part of that sum.

The memo fields (`memo_compress_skips`, `memo_hash_skips`, `memo_find_skips`, `memo_stale`) count the
work `EDEN_SWAP_MEMO` saved. A log from a build before the memo has none of them and passes.
`memo_stale` counts units whose memo did not agree with their bytes: any such unit is a defect of
the memo, and with `EDEN_SWAP_MEMO=1` it can be damage to the guest's memory.

The recover fields (`recover_deadline_cuts`, `recover_lock_cuts`, `recover_try_timeouts`) count
the requests for memory that ended early: at the deadline of `EDEN_RECOVER_DEADLINE_MS` with the
lock held, at that deadline while waiting for the lock, and at the half second a request that never
waits tries the lock for. A count above 0 is not a defect. A log from a build before them has none
and passes.

The pack fields (`memo_pack_defers`, `memo_pack_late`) come with `EDEN_SWAP_MEMO_PACK`: units whose
zstd was put off, and those of them that were packed after all. A line has both or neither.

The hold fields (`pack_hold_max_us`, `pack_hold_p99_us`) are the longest time `pack_mutex` was held,
and the bucket of the 99th percentile (an upper bound, in ms). A line has both or neither, and the
p99 is never more than the maximum.

The plan fields (`plan_slots`, `plan_hit_units`, `plan_new_units`) come with `EDEN_SWAP_PLAN`: the
plans the pure planner made, and the units it placed from the store and as new. A line has all three
or none.

The unit-map fields (`unit_map_reused`, `unit_map_written`, `unit_map_stale`, `unit_map_on`)
come with `EDEN_SWAP_UNIT_MAP`: units that went out again from the store slot the map remembered,
with no compression call, hash, lookup or write, units a guest wrote after the map recorded them,
places the map dropped because the store no longer held them (the store started over or copied a
slot to a new number, and the unit was worked out again), and the switch's state (`1` when the
map ran, `0` when it did not). A line has all four or none, and all three counts are 0 when
`unit_map_on` is 0. The three counts are session-monotonic, like the byte counters: a line that
lowers one is an error. These fields let an operator tell the two logs of AC 5 apart.

A log with no `EDEN_SWAP now` line has no swap report to check and passes: swap may never have
started, or the report may not have come before the log was pulled.

The last-hit markers (`EDEN_SWAP_LAST_HIT now session=.. markers=.. writes=..`, printed with
`EDEN_SWAP_LAST_HIT=1`) say which session last found or appended each store slot. The markers live
in `<cache>/swap/last-hit.bin`, next to `index.bin`, so the store's own two files keep Lichii's
format. With `--last-hit` and `--index`, the check reads the marker file and rejects an index whose
marker is missing (the marker file is shorter than the index), whose marker file is longer than the
index, or whose marker is ahead of the reports' earliest session. A marker of 0 says that no session
with the switch on has found or appended that slot yet, and it is not missing. A log with more than
one report line is checked against the earliest session it names. A malformed `EDEN_SWAP_LAST_HIT`
line leaves the session unknown: the malformed line is then the defect, and the session-level
checks do not run. A log with no `EDEN_SWAP_LAST_HIT` line and an index with no marker file are an
older format: they pass.

The copy line (`EDEN_SWAP_COPY now result=..`, printed with `EDEN_SWAP_HOT_COPY=1` at a launch with a
full store) says what the launch copy did. A log has at most one. `result=copied` gives `copied`,
`zero` and `cap`: the units copied, the units with no hit that were left out, and EDEN_SWAP_MIB in
units. The copy must not pass the cap. With `--last-hit`, the first `copied` markers of the file must
all be above 0 (a filtered copy) and must not rise (last-hit order). `result=skipped` gives `why`,
one of missing, malformed or future: a `started` time that does not start over. `result=failed`
gives `why`, the step that failed (create, read, write, sync or rename), and a failed copy must name
it.

Usage: python3 tools/check-swap-time.py stderr.log [--index index.bin] [--last-hit last-hit.bin]
"""

import argparse
import pathlib
import re
import struct
import sys

NOW = "EDEN_SWAP now"
TIME = "EDEN_SWAP_TIME"
LAST_HIT = "EDEN_SWAP_LAST_HIT"
COPY = "EDEN_SWAP_COPY"
FIELD = re.compile(r"^([a-z][a-z0-9_]*)=([0-9]+)$")
COPY_FIELD = re.compile(r"^([a-z][a-z0-9_]*)=([a-z0-9]+)$")
COPY_RESULTS = ("copied", "skipped", "failed")
COPY_SKIPPED = ("missing", "malformed", "future")
COPY_FAILED = ("create", "read", "write", "sync", "rename")
REQUIRED = (
    "data_write_ms",
    "data_writes",
    "index_write_ms",
    "index_writes",
    "compress_hash_ms",
    "compress_hashes",
    "compare_read_ms",
    "compare_reads",
    "total_ms",
    "end_target",
    "end_budget",
    "end_waiter",
    "end_room",
    "end_none_idle",
    "pack_wait_max_us",
)
STAGES = ("data_write_ms", "index_write_ms", "compress_hash_ms", "compare_read_ms")
MEMO = ("memo_compress_skips", "memo_hash_skips", "memo_find_skips", "memo_stale")
RECOVER = ("recover_deadline_cuts", "recover_lock_cuts", "recover_try_timeouts")
PACK = ("memo_pack_defers", "memo_pack_late")
HOLD = ("pack_hold_max_us", "pack_hold_p99_us")
PLAN = ("plan_slots", "plan_hit_units", "plan_new_units")
UNIT_MAP = ("unit_map_reused", "unit_map_written", "unit_map_stale", "unit_map_on")
BYTES = ("hash_bytes", "found_bytes", "append_bytes", "zero_bytes")
COUNTS = ("fsyncs", "write_calls")
FRAME = ("frame_pack_wait_ms", "frame_fault_read_ms", "frame_alloc_wait_ms")
DENIED = ("denied_rate", "denied_bytes", "denied_wait_ms")
NEW = BYTES + COUNTS + FRAME + DENIED
LAST_HIT_FIELDS = ("session", "markers", "writes")
MARKER_BYTES = 4    # one marker per store slot in last-hit.bin
INDEX_ENTRY_BYTES = 8  # one content hash per store slot in index.bin
SWAP_UNIT_BYTES = 64 * 1024  # one store slot (SwapUnit in src/guest_memory_service.inc)
COPY_REPORT = ("copy_bytes", "copy_ms")
HIT_REPORT = ("hash_hit_pct", "store_growth_mib")


def check_markers(last_hit, index, session, malformed=False):
    """Return the problems of the last-hit marker file, as strings.

    A malformed EDEN_SWAP_LAST_HIT line leaves the session unknown. The malformed line is then
    the defect, and the session-level checks wait for a line that parses.
    """
    problems = []
    if last_hit is None or not last_hit.exists():
        return problems  # (an index from an older format has no marker file)
    try:
        data = last_hit.read_bytes()
    except OSError as error:
        return ["cannot read %s: %s (missing marker file)" % (last_hit, error)]
    if len(data) % MARKER_BYTES:
        return ["%s: %d bytes is not a whole number of %d-byte markers (malformed)"
                % (last_hit, len(data), MARKER_BYTES)]
    units = len(data) // MARKER_BYTES
    if index is not None:
        try:
            size = index.stat().st_size
        except OSError as error:
            return ["cannot read %s: %s (missing index file)" % (index, error)]
        if size % INDEX_ENTRY_BYTES:
            problems.append("%s: %d bytes is not a whole number of %d-byte index entries (malformed)"
                            % (index, size, INDEX_ENTRY_BYTES))
        else:
            entries = size // INDEX_ENTRY_BYTES
            if units < entries:
                problems.append("%s: %d marker(s) for %d index entry(s) (missing marker)"
                                % (last_hit, units, entries))
            elif units > entries:
                problems.append("%s: %d marker(s) for %d index entry(s) (more markers than index)"
                                % (last_hit, units, entries))
            units = min(units, entries)
    values = struct.unpack_from("<%dI" % units, data)
    if any(values):
        if malformed:
            # (The malformed EDEN_SWAP_LAST_HIT line is the defect. Its session is unknown, so
            # neither "missing session" nor "ahead of session" can be stated.)
            pass
        elif session is None:
            problems.append("%s: %d marker(s), but the log has no %s line (missing session)"
                            % (last_hit, len(values), LAST_HIT))
        else:
            for number, value in enumerate(values):
                if value > session:
                    problems.append("%s: marker %d = %d is ahead of session %d (ahead of session)"
                                    % (last_hit, number, value, session))
    return problems


def check_copy(copies, last_hit, malformed):
    """Return the problems of the launch copy's EDEN_SWAP_COPY lines, as strings."""
    problems = []
    if len(copies) > 1:
        problems.append("%d %s lines: one copy per launch (malformed)" % (len(copies), COPY))
    for number, tokens in copies:
        if len(tokens) < 2 or tokens[1] != "now":
            problems.append("line %d: %s must be followed by now (malformed)" % (number, COPY))
            continue
        values = {}
        broken = False
        for token in tokens[2:]:
            match = COPY_FIELD.match(token)
            if match is None:
                problems.append("line %d: %r is not key=value (malformed)" % (number, token))
                broken = True
                continue
            key, value = match.group(1), match.group(2)
            if key in values:
                problems.append("line %d: %s appears twice (malformed)" % (number, key))
                broken = True
                continue
            values[key] = value
        if broken:
            continue
        result = values.get("result")
        if result not in COPY_RESULTS:
            problems.append("line %d: result=%s is not copied, skipped or failed (malformed)"
                            % (number, result))
            continue
        if result == "skipped":
            why = values.get("why")
            if why not in COPY_SKIPPED:
                problems.append("line %d: skipped why=%s is not missing, malformed or future (malformed)"
                                % (number, why))
            continue
        if result == "failed":
            why = values.get("why")
            if why is None:
                problems.append("line %d: failed without why (unnamed failure)" % number)
            elif why not in COPY_FAILED:
                problems.append("line %d: failed why=%s is not a copy step (malformed)" % (number, why))
        numbers = [values.get(key, "") for key in ("copied", "cap")]
        if result == "copied":
            numbers.append(values.get("zero", ""))
        if not all(part.isdigit() for part in numbers):
            problems.append("line %d: %s needs copied, cap and zero as counts (malformed)" % (number, result))
            continue
        copied, cap = int(values["copied"]), int(values["cap"])
        if copied > cap:
            problems.append("line %d: copied=%d is more than cap=%d (over cap)" % (number, copied, cap))
        report = [key for key in COPY_REPORT if key in values]
        if report and result != "copied":
            problems.append("line %d: %s on a %s copy (malformed)" % (number, report[0], result))
        elif report and len(report) != len(COPY_REPORT):
            problems.append("line %d: missing %s (malformed)"
                            % (number, ", ".join(key for key in COPY_REPORT if key not in values)))
        elif report and not all(values[key].isdigit() for key in COPY_REPORT):
            problems.append("line %d: copy_bytes and copy_ms need counts (malformed)" % number)
        elif report and int(values["copy_bytes"]) != copied * SWAP_UNIT_BYTES:
            problems.append("line %d: copy_bytes=%s is not copied=%d units of %d bytes (copy size)"
                            % (number, values["copy_bytes"], copied, SWAP_UNIT_BYTES))
        if result == "copied" and last_hit is not None and last_hit.exists() and not malformed:
            data = last_hit.read_bytes()
            if len(data) < copied * MARKER_BYTES:
                problems.append("%s: %d marker(s) for %d copied unit(s) (missing marker)"
                                % (last_hit, len(data) // MARKER_BYTES, copied))
                continue
            markers = struct.unpack_from("<%dI" % copied, data)
            for slot in range(copied):
                if markers[slot] == 0:
                    problems.append("%s: marker %d is 0, a unit with no hit was copied (filter)"
                                    % (last_hit, slot))
                if slot + 1 < copied and markers[slot] < markers[slot + 1]:
                    problems.append("%s: marker %d = %d is below marker %d = %d (not in last-hit order)"
                                    % (last_hit, slot, markers[slot], slot + 1, markers[slot + 1]))
    return problems


def check_store(stores):
    """Return the problems of the hit-rate and growth fields of the store lines, as strings."""
    problems = []
    for number, tokens in stores:
        values = {}
        for token in tokens[2:]:
            key, _, value = token.partition("=")
            if key not in HIT_REPORT:
                continue
            if key in values:
                problems.append("line %d: %s appears twice (malformed)" % (number, key))
            values[key] = value
        if not values:
            continue
        if len(values) != len(HIT_REPORT):
            problems.append("line %d: missing %s (malformed)"
                            % (number, ", ".join(key for key in HIT_REPORT if key not in values)))
        elif not all(value.isdigit() for value in values.values()):
            problems.append("line %d: hash_hit_pct and store_growth_mib need counts (malformed)" % number)
        elif int(values["hash_hit_pct"]) > 100:
            problems.append("line %d: hash_hit_pct=%s is more than 100 (malformed)"
                            % (number, values["hash_hit_pct"]))
    return problems


def check(text, last_hit=None, index=None):
    """Return the problems found in the log, as strings."""
    problems = []
    nows = 0
    times = []
    last_hits = []
    copies = []
    stores = []
    for number, line in enumerate(text.splitlines(), 1):
        tokens = line.split()
        if len(tokens) >= 2 and tokens[0] == "EDEN_SWAP" and tokens[1] == "now":
            nows += 1
            stores.append((number, tokens))
        elif tokens and tokens[0] == TIME:
            times.append((number, tokens))
        elif tokens and tokens[0] == LAST_HIT:
            last_hits.append((number, tokens))
        elif tokens and tokens[0] == COPY:
            copies.append((number, tokens))
    session = None
    malformed = False
    sessions = []
    if last_hits:
        if len(last_hits) != nows:
            problems.append("%d %s line(s) for %d EDEN_SWAP now line(s)"
                            % (len(last_hits), LAST_HIT, nows))
        for number, tokens in last_hits:
            if len(tokens) < 2 or tokens[1] != "now":
                problems.append("line %d: %s must be followed by now (malformed)" % (number, LAST_HIT))
                malformed = True
                continue
            values = {}
            broken = False
            token_broken = False
            for token in tokens[2:]:
                match = FIELD.match(token)
                if match is None:
                    problems.append("line %d: %r is not key=count (malformed)" % (number, token))
                    broken = token_broken = True
                    continue
                key, value = match.group(1), int(match.group(2))
                if key in values:
                    problems.append("line %d: %s appears twice (malformed)" % (number, key))
                    broken = True
                    continue
                values[key] = value
            # (A token that does not parse may be the field the check would call missing, so the
            # malformed token is the only problem to report for this line.)
            if not token_broken:
                absent = [key for key in LAST_HIT_FIELDS if key not in values]
                if absent:
                    problems.append("line %d: missing %s (malformed)" % (number, ", ".join(absent)))
                    broken = True
                if "session" in values and values["session"] == 0:
                    problems.append("line %d: session=0 (malformed)" % number)
                    broken = True
            if broken:
                malformed = True
            else:
                sessions.append(values["session"])
        # (Every report line carries the same session in one run. The earliest is the strictest:
        # a marker that is ahead of it is ahead of a report the log already holds.)
        session = min(sessions) if sessions else None
    problems += check_copy(copies, last_hit, malformed)
    problems += check_store(stores)
    if not times:
        if nows:
            problems.append("%d EDEN_SWAP now line(s), but no EDEN_SWAP_TIME line (missing)"
                            % nows)
        return problems + check_markers(last_hit, index, session, malformed)
    if len(times) != nows:
        problems.append("%d EDEN_SWAP_TIME line(s) for %d EDEN_SWAP now line(s)"
                        % (len(times), nows))
    previous_bytes = None
    previous_map = None
    for number, tokens in times:
        if len(tokens) < 2 or tokens[1] != "now":
            problems.append("line %d: EDEN_SWAP_TIME must be followed by now (malformed)" % number)
            continue
        values = {}
        broken = False
        token_broken = False
        for token in tokens[2:]:
            match = FIELD.match(token)
            if match is None:
                problems.append("line %d: %r is not key=count (malformed)" % (number, token))
                broken = token_broken = True
                continue
            key, value = match.group(1), int(match.group(2))
            if key in values:
                problems.append("line %d: %s appears twice (malformed)" % (number, key))
                broken = True
                continue
            values[key] = value
        absent = [key for key in REQUIRED if key not in values]
        if absent:
            problems.append("line %d: missing %s (malformed)" % (number, ", ".join(absent)))
            broken = True
        for group in (MEMO, PACK, HOLD, PLAN, RECOVER, UNIT_MAP):
            found = [key for key in group if key in values]
            if found and len(found) != len(group):
                problems.append("line %d: missing %s (malformed)"
                                % (number, ", ".join(key for key in group if key not in values)))
                broken = True
        if "unit_map_on" in values and values["unit_map_on"] not in (0, 1):
            problems.append("line %d: unit_map_on=%d is not 0 or 1 (malformed)"
                            % (number, values["unit_map_on"]))
            broken = True
        elif ("unit_map_on" in values and values["unit_map_on"] == 0 and
              (values.get("unit_map_reused", 0) != 0 or values.get("unit_map_written", 0) != 0 or
               values.get("unit_map_stale", 0) != 0)):
            problems.append("line %d: unit_map_reused=%d, unit_map_written=%d and unit_map_stale=%d"
                            " with unit_map_on=0 (the map cannot count with the switch off)"
                            % (number, values.get("unit_map_reused", 0),
                               values.get("unit_map_written", 0),
                               values.get("unit_map_stale", 0)))
            broken = True
        found = [key for key in NEW if key in values]
        if found and not token_broken and len(found) != len(NEW):
            problems.append("line %d: missing %s (malformed)"
                            % (number, ", ".join(key for key in NEW if key not in values)))
            broken = True
        if broken:
            continue
        if "hash_bytes" in values:
            expected = values["found_bytes"] + values["append_bytes"] + values["zero_bytes"]
            if values["hash_bytes"] != expected:
                problems.append("line %d: hash_bytes=%d is not found_bytes=%d + append_bytes=%d"
                                " + zero_bytes=%d (byte mismatch)"
                                % (number, values["hash_bytes"], values["found_bytes"],
                                   values["append_bytes"], values["zero_bytes"]))
            if previous_bytes is not None:
                for key in BYTES:
                    if values[key] < previous_bytes[key]:
                        problems.append("line %d: %s=%d is less than %d on the line before (not monotonic)"
                                        % (number, key, values[key], previous_bytes[key]))
            previous_bytes = {key: values[key] for key in BYTES}
        # (The unit-map counts are session-monotonic, like the byte counters: a line that lowers
        # one names a reset the line must not make.)
        if "unit_map_on" in values:
            current_map = {key: values[key] for key in UNIT_MAP}
            if previous_map is not None:
                for key in UNIT_MAP[:3]:
                    if current_map[key] < previous_map[key]:
                        problems.append("line %d: %s=%d is less than %d on the line before (not monotonic)"
                                        % (number, key, current_map[key], previous_map[key]))
            previous_map = current_map
        if values.get("memo_pack_late", 0) > values.get("memo_pack_defers", 0):
            problems.append("line %d: memo_pack_late=%d is more than memo_pack_defers=%d (malformed)"
                            % (number, values["memo_pack_late"], values["memo_pack_defers"]))
        if values.get("pack_hold_p99_us", 0) > values.get("pack_hold_max_us", 0):
            problems.append("line %d: pack_hold_p99_us=%d is more than pack_hold_max_us=%d (malformed)"
                            % (number, values["pack_hold_p99_us"], values["pack_hold_max_us"]))
        if values.get("memo_stale", 0) != 0:
            problems.append("line %d: memo_stale=%d, the memo did not agree with a unit's bytes"
                            " (stale)" % (number, values["memo_stale"]))
        total = values["total_ms"]
        stage_sum = sum(values[key] for key in STAGES)
        if abs(stage_sum - total) > 0.05 * total:
            problems.append("line %d: stages add up to %d ms, not within 5%% of total_ms=%d"
                            % (number, stage_sum, total))
    return problems + check_markers(last_hit, index, session, malformed)


def main():
    parser = argparse.ArgumentParser(description="Check the EDEN_SWAP_TIME lines of a session log.")
    parser.add_argument("log", type=pathlib.Path, help="a stderr.log pulled from the console")
    parser.add_argument("--index", type=pathlib.Path,
                        help="the store's index.bin, for the number of store slots")
    parser.add_argument("--last-hit", type=pathlib.Path,
                        help="the store's last-hit.bin marker file")
    args = parser.parse_args()
    try:
        text = args.log.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        print("cannot read %s: %s" % (args.log, error), file=sys.stderr)
        return 2
    problems = check(text, args.last_hit, args.index)
    if problems:
        for problem in problems:
            print(problem, file=sys.stderr)
        return 1
    print("%s: EDEN_SWAP_TIME lines are present and well formed" % args.log)
    return 0


if __name__ == "__main__":
    sys.exit(main())
