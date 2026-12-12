#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/check-cpu-frame.py against the fixture logs in fixtures/cpu-frame/."""

import pathlib
import subprocess
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SCRIPT = HERE / "check-cpu-frame.py"
FIXTURES = HERE.parent / "fixtures" / "cpu-frame"


def run(name):
    return subprocess.run([sys.executable, "-B", str(SCRIPT), str(FIXTURES / name)],
                          capture_output=True, text=True)


class CheckCpuFrame(unittest.TestCase):
    def test_good_log_passes_and_sums_up(self):
        done = run("good.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("lines=2 frames=320 mean_frame_ms=33.69", done.stdout)
        self.assertIn("busiest: core0=1 gpuback=1", done.stdout)
        # core0: cpu (27.10*185 + 20*135)/320 = 24.10, jit (25.90*185 + 30*135)/320 = 27.63
        self.assertIn("core0: cpu_ms=24.10 jit_ms=27.63 jit/cpu=115% runs=221", done.stdout)
        self.assertIn("core4: -", done.stdout)
        self.assertIn("gpuback: cpu_ms=29.24", done.stdout)
        self.assertIn("gpurender: core=5", done.stdout)

    def test_no_render_thread_line_fails(self):
        done = run("no-render-thread.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("EDEN_CPU_FRAME_THREAD", done.stderr)

    def test_unpinned_render_thread_passes(self):
        done = run("render-unpinned.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("gpurender: core=unpinned", done.stdout)

    def test_no_line_fails(self):
        done = run("missing.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("missing", done.stderr)

    def test_malformed_core_fails(self):
        done = run("malformed.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("malformed", done.stderr)

    def test_busiest_is_not_the_largest_fails(self):
        done = run("busiest.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("another thread", done.stderr)

    def test_busiest_share_disagrees_fails(self):
        done = run("share.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("(busiest)", done.stderr)

    def test_window_without_frames_and_failed_clock_pass(self):
        done = run("idle.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("lines=1 frames=185", done.stdout)


if __name__ == "__main__":
    unittest.main()
