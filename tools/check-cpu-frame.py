#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check and sum up the EDEN_CPU_FRAME lines of a pulled session log.

With EDEN_CPU_FRAME=1 the emulator prints one line on stderr about every 5 s
(Eglantine/src/common/eden_cpu_frame.h):

  EDEN_CPU_FRAME window_ms=5380 frames=185 frame_ms=29.08 core0=27.10/25.90/310 ... core5=-
      gpu=9.80 gpuback=24.30 vkworker=6.10 busiest=core0:93

`coreN` is `<cpu>/<jit>/<runs>` in ms per frame and JIT entries per frame; `-` is "no reading".
This check reads a stderr.log pulled from the console and fails when:

  - the log has no `EDEN_CPU_FRAME` line (missing),
  - the log has no `EDEN_CPU_FRAME_THREAD` line that names GPURender and its core (missing),
  - a line is malformed (a field missing, repeated, unknown, or not a number),
  - `busiest` names a thread that has no reading on its line, or a thread that is not the one
    with the largest CPU time, or a share that is more than 2 points from `<cpu>` / `frame_ms`
    (busiest).

Then it prints, over all the lines: the frames and the mean frame time, how often each thread was
the busiest, each thread's CPU time per frame (weighted by frames), and for each guest core the
share of its CPU time that the JIT's wall time covers (`jit/cpu`) and the JIT entries per frame.
A `jit/cpu` above 100% means the core waited inside guest code. Lines with `frames=0` are checked
but not summed up.

Usage: python3 tools/check-cpu-frame.py stderr.log
"""

import argparse
import pathlib
import re
import sys

TAG = "EDEN_CPU_FRAME"
RENDER_TAG = "EDEN_CPU_FRAME_THREAD"
RENDER_CORE = re.compile(r"^([0-9]+|unpinned|shared-guest)$")
CORES = tuple("core%d" % index for index in range(6))
OTHERS = ("gpu", "gpuback", "vkworker")
THREADS = CORES + OTHERS
HEAD = ("window_ms", "frames", "frame_ms")
NUMBER = re.compile(r"^-?[0-9]+(\.[0-9]+)?$")
SHARE_SLACK = 2.0  # points: the line rounds ms to 0.01 and the share to 1


def parse(tokens):
    """Return (values, problems) of one line's tokens after the tag."""
    values, problems = {}, []
    for token in tokens:
        key, sep, text = token.partition("=")
        if not sep or key not in HEAD + THREADS + ("busiest",):
            problems.append("%r is not a known key=value (malformed)" % token)
            continue
        if key in values:
            problems.append("%s appears twice (malformed)" % key)
            continue
        if key == "busiest":
            name, colon, share = text.partition(":")
            if text == "-":
                values[key] = None
            elif colon and name in THREADS and NUMBER.match(share):
                values[key] = (name, float(share))
            else:
                problems.append("%r is not busiest=<thread>:<percent> (malformed)" % token)
        elif text == "-" and key in THREADS:
            values[key] = None
        elif key in CORES:
            parts = text.split("/")
            if len(parts) == 3 and all(NUMBER.match(part) for part in parts):
                values[key] = tuple(float(part) for part in parts)
            else:
                problems.append("%r is not %s=<cpu>/<jit>/<runs> (malformed)" % (token, key))
        elif NUMBER.match(text):
            values[key] = float(text)
        else:
            problems.append("%r is not a number (malformed)" % token)
    absent = [key for key in HEAD + THREADS + ("busiest",) if key not in values]
    if absent and not problems:
        problems.append("missing %s (malformed)" % ", ".join(absent))
    return values, problems


def cpu_of(values, name):
    """A thread's CPU ms per frame, or None without a reading (a failed clock prints -1.00)."""
    value = values.get(name)
    if value is None:
        return None
    cpu = value[0] if name in CORES else value
    return cpu if cpu >= 0 else None


def check(text):
    """Return (problems, lines): the problems as strings, the well-formed lines as dicts."""
    problems, lines, seen = [], [], 0
    for number, line in enumerate(text.splitlines(), 1):
        tokens = line.split()
        if not tokens or tokens[0] != TAG:
            continue
        seen += 1
        values, found = parse(tokens[1:])
        if found:
            problems.extend("line %d: %s" % (number, problem) for problem in found)
            continue
        busiest = values["busiest"]
        if busiest is not None:
            name, share = busiest
            cpu = cpu_of(values, name)
            top = max((cpu_of(values, thread) or 0.0) for thread in THREADS)
            if cpu is None:
                problems.append("line %d: busiest=%s has no reading on the line (busiest)"
                                % (number, name))
            elif cpu + 0.011 < top:
                problems.append("line %d: busiest=%s has %.2f ms, another thread has %.2f (busiest)"
                                % (number, name, cpu, top))
            elif values["frame_ms"] > 0 and \
                    abs(100.0 * cpu / values["frame_ms"] - share) > SHARE_SLACK:
                problems.append("line %d: busiest=%s:%.0f, but %.2f / %.2f ms is %.0f%% (busiest)"
                                % (number, name, share, cpu, values["frame_ms"],
                                   100.0 * cpu / values["frame_ms"]))
        lines.append(values)
    if not seen:
        problems.append("no EDEN_CPU_FRAME line (missing): is EDEN_CPU_FRAME=1 in env.txt?")
    return problems, lines


def render_thread(text):
    """Return (problems, cores): the core named on each EDEN_CPU_FRAME_THREAD GPURender line."""
    problems, cores = [], []
    for number, line in enumerate(text.splitlines(), 1):
        tokens = line.split()
        if not tokens or tokens[0] != RENDER_TAG:
            continue
        fields = dict(token.partition("=")[::2] for token in tokens[1:])
        if sorted(fields) != ["core", "name"] or fields["name"] != "GPURender" \
                or not RENDER_CORE.match(fields["core"]):
            problems.append("line %d: %s is not name=GPURender core=<N|unpinned|shared-guest> "
                            "(malformed)" % (number, RENDER_TAG))
            continue
        cores.append(fields["core"])
    if not cores:
        problems.append("no %s line for GPURender (missing): is EDEN_CPU_FRAME=1 in env.txt?"
                        % RENDER_TAG)
    return problems, cores


def summary(lines):
    """Return the report's text lines for the well-formed lines with frames."""
    lines = [values for values in lines if values["frames"] > 0]
    frames = sum(values["frames"] for values in lines)
    out = []
    if not frames:
        return ["no line with frames: nothing to sum up"]
    window = sum(values["window_ms"] for values in lines)
    out.append("lines=%d frames=%d mean_frame_ms=%.2f" % (len(lines), frames, window / frames))
    counts = {}
    for values in lines:
        if values["busiest"] is not None:
            counts[values["busiest"][0]] = counts.get(values["busiest"][0], 0) + 1
    order = sorted(counts.items(), key=lambda item: (-item[1], item[0]))
    out.append("busiest: " + (" ".join("%s=%d" % item for item in order) if order else "-"))
    for name in THREADS:
        read = [values for values in lines if cpu_of(values, name) is not None]
        weight = sum(values["frames"] for values in read)
        if not weight:
            out.append("%s: -" % name)
            continue
        cpu = sum(cpu_of(values, name) * values["frames"] for values in read) / weight
        if name not in CORES:
            out.append("%s: cpu_ms=%.2f" % (name, cpu))
            continue
        jit = sum(values[name][1] * values["frames"] for values in read) / weight
        runs = sum(values[name][2] * values["frames"] for values in read) / weight
        share = "%.0f%%" % (100.0 * jit / cpu) if cpu > 0 else "-"
        out.append("%s: cpu_ms=%.2f jit_ms=%.2f jit/cpu=%s runs=%.0f" % (name, cpu, jit, share, runs))
    return out


def main():
    parser = argparse.ArgumentParser(description="Check the EDEN_CPU_FRAME lines of a session log.")
    parser.add_argument("log", type=pathlib.Path, help="a stderr.log pulled from the console")
    args = parser.parse_args()
    try:
        text = args.log.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        print("cannot read %s: %s" % (args.log, error), file=sys.stderr)
        return 2
    problems, lines = check(text)
    render_problems, cores = render_thread(text)
    problems.extend(render_problems)
    if cores:
        print("gpurender: core=%s" % cores[-1])
    for line in summary(lines) if lines else ():
        print(line)
    if problems:
        for problem in problems:
            print(problem, file=sys.stderr)
        return 1
    print("%s: EDEN_CPU_FRAME lines are present and well formed" % args.log)
    return 0


if __name__ == "__main__":
    sys.exit(main())
