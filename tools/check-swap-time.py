#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the EDEN_SWAP_TIME lines of a pulled session log.

The guest memory service prints one `EDEN_SWAP now` line every 20 s, and with
EDEN_SWAP_TIMERS=1 one `EDEN_SWAP_TIME now` line next to it. The time line splits the swap work into
data writes, index writes, compression and hash, and compare reads, and counts why each keeper call
ended. This check reads a stderr.log pulled from the console and fails when:

  - an `EDEN_SWAP now` line has no `EDEN_SWAP_TIME` line,
  - a `EDEN_SWAP_TIME` line is malformed (a field missing, repeated, or not a count in ms),
  - the four stage times differ from their total by more than 5%.

The total is the sum of data write, index write, compression and hash, and compare read. The
`pack_wait_max_us` field is reported on its own and is not part of that sum.

A log with no `EDEN_SWAP now` line has no swap report to check and passes: swap may never have
started, or the report may not have come before the log was pulled.

Usage: python3 tools/check-swap-time.py stderr.log
"""

import argparse
import pathlib
import re
import sys

NOW = "EDEN_SWAP now"
TIME = "EDEN_SWAP_TIME"
FIELD = re.compile(r"^([a-z][a-z0-9_]*)=([0-9]+)$")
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


def check(text):
    """Return the problems found in the log, as strings."""
    problems = []
    nows = 0
    times = []
    for number, line in enumerate(text.splitlines(), 1):
        tokens = line.split()
        if len(tokens) >= 2 and tokens[0] == "EDEN_SWAP" and tokens[1] == "now":
            nows += 1
        elif tokens and tokens[0] == TIME:
            times.append((number, tokens))
    if not times:
        if nows:
            problems.append("%d EDEN_SWAP now line(s), but no EDEN_SWAP_TIME line (missing)"
                            % nows)
        return problems
    if len(times) != nows:
        problems.append("%d EDEN_SWAP_TIME line(s) for %d EDEN_SWAP now line(s)"
                        % (len(times), nows))
    for number, tokens in times:
        if len(tokens) < 2 or tokens[1] != "now":
            problems.append("line %d: EDEN_SWAP_TIME must be followed by now (malformed)" % number)
            continue
        values = {}
        broken = False
        for token in tokens[2:]:
            match = FIELD.match(token)
            if match is None:
                problems.append("line %d: %r is not key=count (malformed)" % (number, token))
                broken = True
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
        if broken:
            continue
        total = values["total_ms"]
        stage_sum = sum(values[key] for key in STAGES)
        if abs(stage_sum - total) > 0.05 * total:
            problems.append("line %d: stages add up to %d ms, not within 5%% of total_ms=%d"
                            % (number, stage_sum, total))
    return problems


def main():
    parser = argparse.ArgumentParser(description="Check the EDEN_SWAP_TIME lines of a session log.")
    parser.add_argument("log", type=pathlib.Path, help="a stderr.log pulled from the console")
    args = parser.parse_args()
    try:
        text = args.log.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        print("cannot read %s: %s" % (args.log, error), file=sys.stderr)
        return 2
    problems = check(text)
    if problems:
        for problem in problems:
            print(problem, file=sys.stderr)
        return 1
    print("%s: EDEN_SWAP_TIME lines are present and well formed" % args.log)
    return 0


if __name__ == "__main__":
    sys.exit(main())
