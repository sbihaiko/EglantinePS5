#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/summarize-mkw-baseline.py against the fixture runs in fixtures/mkw-baseline/.

Each expected value is worked out by hand from the fixture lines, not read from the script.
"""

import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SCRIPT = HERE / "summarize-mkw-baseline.py"
FIXTURES = HERE.parent / "fixtures" / "mkw-baseline"


def summarize(runs, skip=1):
    args = [sys.executable, "-B", str(SCRIPT), "--skip-windows", str(skip)]
    for cache, directory in runs:
        args += ["--run", f"{cache}:{directory}"]
    return subprocess.run(args, capture_output=True, text=True)


def fixture(name):
    return FIXTURES / name


class SummarizeMkwBaseline(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        done = summarize([("warm", fixture("warm-a")), ("warm", fixture("warm-b")),
                          ("cold", fixture("cold-a"))])
        cls.result = json.loads(done.stdout) if done.returncode == 0 else None
        cls.stderr = done.stderr
        cls.returncode = done.returncode

    def run_named(self, name):
        self.assertIsNotNone(self.result, self.stderr)
        return next(run for run in self.result["runs"] if run["name"] == name)

    def test_warm_run_metrics(self):
        # Windows after the intro: 300+290+300 frames in 15 s; p99 medians 30, 40, 20 ms;
        # 4 of 890 frames over 50 ms.
        run = self.run_named("warm-a")
        self.assertEqual(run["cache"], "warm")
        self.assertEqual(run["windows"], 3)
        self.assertEqual(run["mean_fps"], 59.33)
        self.assertEqual(run["p99_frame_ms"], 30.0)
        self.assertEqual(run["share_over_50ms"], 0.004494)
        self.assertEqual(run["peak_guest_memory_mib"], 4100)
        self.assertEqual(run["peak_device_memory_mib"], 2048)
        self.assertEqual(run["peak_swap_mib"], 6000)
        self.assertEqual(run["shader_stall_ms"], 350.5)

    def test_cold_run_without_device_line_reports_null(self):
        # 720 frames in 15 s; p99 medians 60, 70, 65 ms; 30 of 720 frames over 50 ms.
        run = self.run_named("cold-a")
        self.assertEqual(run["cache"], "cold")
        self.assertEqual(run["mean_fps"], 48.0)
        self.assertEqual(run["p99_frame_ms"], 65.0)
        self.assertEqual(run["share_over_50ms"], 0.041667)
        self.assertEqual(run["peak_guest_memory_mib"], 4300)
        self.assertIsNone(run["peak_device_memory_mib"])
        self.assertEqual(run["peak_swap_mib"], 7000)
        self.assertEqual(run["shader_stall_ms"], 1200.0)

    def test_noise_band_uses_warm_runs_only(self):
        band = self.result["noise_band"]["warm"]
        self.assertEqual(band["mean_fps"], [59.33, 60.0])
        self.assertEqual(band["p99_frame_ms"], [25.0, 30.0])
        self.assertEqual(band["share_over_50ms"], [0.0, 0.004494])
        self.assertEqual(band["peak_guest_memory_mib"], [4000, 4100])
        self.assertEqual(band["peak_device_memory_mib"], [1024, 2048])
        self.assertEqual(band["peak_swap_mib"], [6000, 6000])
        self.assertEqual(band["shader_stall_ms"], [100.0, 350.5])

    def test_cold_band_is_kept_apart(self):
        band = self.result["noise_band"]["cold"]
        self.assertEqual(band["mean_fps"], [48.0, 48.0])
        self.assertIsNone(band["peak_device_memory_mib"])

    def test_few_runs_warn(self):
        self.assertIn("fewer than five runs", self.result["warnings"])
        self.assertIn("fewer than three warm runs", self.result["warnings"])

    def test_missing_run_directory_fails(self):
        done = summarize([("warm", FIXTURES / "does-not-exist")])
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("not a run directory", done.stderr)

    def test_run_without_frame_windows_reports_null_and_warns(self):
        with tempfile.TemporaryDirectory() as tmp:
            empty = pathlib.Path(tmp) / "empty"
            empty.mkdir()
            (empty / "heap.log").write_text("boot line\n")
            done = summarize([("warm", empty)], skip=0)
            self.assertEqual(done.returncode, 0, done.stderr)
            result = json.loads(done.stdout)
        run = result["runs"][0]
        self.assertEqual(run["windows"], 0)
        self.assertIsNone(run["mean_fps"])
        self.assertIsNone(run["p99_frame_ms"])
        self.assertIsNone(run["share_over_50ms"])
        self.assertIsNone(run["peak_guest_memory_mib"])
        self.assertIsNone(run["shader_stall_ms"])
        self.assertIn("empty: no frame windows after the skip", result["warnings"])


if __name__ == "__main__":
    unittest.main()
