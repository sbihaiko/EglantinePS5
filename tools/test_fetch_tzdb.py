#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the time zone database fetch (#230).

A release build takes the tzdb tree from tools/fetch-tzdb.sh, not from a live download at CMake
configure time. A tree that is already present needs no network, and every CMake configure of the
release workflow and of the headless native build receives LICHII_TZDB_PATH.
"""

import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
FETCH = ROOT / "tools" / "fetch-tzdb.sh"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
NATIVE = ROOT / "tools" / "build-headless-native.sh"


class FetchTzdbTest(unittest.TestCase):
    def test_present_tree_is_used_without_network(self):
        with tempfile.TemporaryDirectory() as dest:
            pathlib.Path(dest, "zoneinfo").mkdir()
            env = dict(os.environ, https_proxy="http://127.0.0.1:9", HTTPS_PROXY="http://127.0.0.1:9")
            run = subprocess.run(
                ["bash", str(FETCH), dest], capture_output=True, text=True, env=env, timeout=60
            )
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout.strip().splitlines()[-1], dest)

    def test_release_workflow_fetches_tzdb_in_each_job(self):
        text = WORKFLOW.read_text()
        self.assertEqual(text.count("bash tools/fetch-tzdb.sh"), 3)

    def test_release_configures_pass_tzdb_path(self):
        text = WORKFLOW.read_text()
        self.assertEqual(text.count("-DLICHII_TZDB_PATH="), 2)

    def test_headless_native_configure_passes_tzdb_path(self):
        self.assertIn('-DLICHII_TZDB_PATH="${LICHII_TZDB_PATH:-}"', NATIVE.read_text())


if __name__ == "__main__":
    unittest.main()
