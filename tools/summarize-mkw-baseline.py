#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns the logs of Mario Kart World baseline runs into the baseline metrics and the noise band.

Each run is a directory with the copies heap.log, stderr.log and eden_log.txt, as
docs/MKW-BASELINE-PROCEDURE.md describes. Give each run its cache state:

  python3 tools/summarize-mkw-baseline.py --skip-windows 1 \
    --run warm:RUNS/warm-1 --run cold:RUNS/cold-1 ...

Prints JSON with one object per run, the noise band per cache state, and warnings. A metric
without its source line is null. The script does not fill a gap with a number.
"""
import argparse
import json
import pathlib
import re
import statistics
import sys

FILES = ("heap.log", "stderr.log", "eden_log.txt")
FRAME = re.compile(r"EDEN_VULKAN_FRAME frames=(\d+) seconds=([\d.]+) ")
HIST = re.compile(r"EDEN_FRAME_HIST frames=(\d+) over50=(\d+) p50_ms=[\d.]+ p99_ms=([\d.]+) ")
GUEST_MEMORY = re.compile(r"the guest's memory holds (\d+) MiB")
SWAP = re.compile(r"EDEN_SWAP now .*?store=(\d+)MiB")
DEVICE = re.compile(r"MKW_GC frame=\d+ usage=(\d+)")
STALL = re.compile(r"Runtime pipelines in the last 10 s: \d+ built, ([\d.]+) ms on the GPU thread")
BAND_METRICS = ("mean_fps", "p99_frame_ms", "share_over_50ms", "peak_guest_memory_mib",
                "peak_device_memory_mib", "peak_swap_mib", "shader_stall_ms")


def read_run(directory):
    if not directory.is_dir():
        sys.exit(f"not a run directory: {directory}")
    return "\n".join((directory / name).read_text(errors="replace")
                     for name in FILES if (directory / name).exists())


def summarize_run(name, cache, text, skip):
    frames = [(int(count), float(seconds)) for count, seconds in FRAME.findall(text)][skip:]
    hist = [(int(count), int(over), float(p99)) for count, over, p99 in HIST.findall(text)][skip:]
    guest = [int(mib) for mib in GUEST_MEMORY.findall(text)]
    device = [int(usage) >> 20 for usage in DEVICE.findall(text)]
    swap = [int(mib) for mib in SWAP.findall(text)]
    stall = [float(ms) for ms in STALL.findall(text)]
    return {
        "name": name,
        "cache": cache,
        "windows": len(frames),
        "mean_fps": round(sum(c for c, _ in frames) / sum(s for _, s in frames), 2) if frames else None,
        "p99_frame_ms": statistics.median(p99 for _, _, p99 in hist) if hist else None,
        "share_over_50ms": round(sum(o for _, o, _ in hist) / sum(c for c, _, _ in hist), 6) if hist else None,
        "peak_guest_memory_mib": max(guest) if guest else None,
        "peak_device_memory_mib": max(device) if device else None,
        "peak_swap_mib": max(swap) if swap else None,
        "shader_stall_ms": round(sum(stall), 1) if stall else None,
    }


def noise_band(rows):
    band = {}
    for metric in BAND_METRICS:
        values = [row[metric] for row in rows if row[metric] is not None]
        band[metric] = [min(values), max(values)] if values else None
    return band


def main(argv=None):
    parser = argparse.ArgumentParser(description="Summarize Mario Kart World baseline runs.")
    parser.add_argument("--skip-windows", type=int, default=0,
                        help="frame windows at the start of each run to drop (the intro)")
    parser.add_argument("--run", action="append", required=True, metavar="CACHE:DIR",
                        help="one run directory; CACHE is warm or cold")
    args = parser.parse_args(argv)
    runs, warnings = [], []
    for spec in args.run:
        cache, _, path = spec.partition(":")
        if cache not in ("warm", "cold") or not path:
            parser.error(f"--run takes warm:DIR or cold:DIR, not {spec}")
        directory = pathlib.Path(path)
        row = summarize_run(directory.name, cache, read_run(directory), args.skip_windows)
        if row["windows"] == 0:
            warnings.append(f"{directory.name}: no frame windows after the skip")
        runs.append(row)
    warm = [row for row in runs if row["cache"] == "warm"]
    cold = [row for row in runs if row["cache"] == "cold"]
    if len(runs) < 5:
        warnings.append("fewer than five runs")
    if len(warm) < 3:
        warnings.append("fewer than three warm runs")
    if len(cold) < 2:
        warnings.append("fewer than two cold runs")
    result = {
        "runs": runs,
        "noise_band": {"warm": noise_band(warm), "cold": noise_band(cold)},
        "warnings": warnings,
    }
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
