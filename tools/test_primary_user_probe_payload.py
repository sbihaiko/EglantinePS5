#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the resident primary-user probe payload log fields (spec #195, issue #228).

Compiles headless/primary_user_payload_check.cpp with the host C++ compiler and runs it. The check
holds the expected log lines of the payload, the debounce rule, the shell switch read and the
kernel record bounds. The test
needs no console and no PS5 SDK.
"""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = ROOT / "headless" / "primary_user_payload_check.cpp"


class PrimaryUserProbePayloadCheck(unittest.TestCase):
    def test_log_fields_and_switches(self):
        compiler = os.environ.get("CXX") or shutil.which("c++") or "/usr/bin/c++"
        with tempfile.TemporaryDirectory() as scratch:
            binary = pathlib.Path(scratch) / "primary_user_payload_check"
            build = subprocess.run(
                [compiler, "-std=c++20", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                 f"-I{ROOT / 'headless'}", "-o", str(binary), str(SOURCE)],
                capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("eden-primary-user-payload-check: ok", run.stdout)


if __name__ == "__main__":
    unittest.main()
