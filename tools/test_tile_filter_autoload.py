#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/tile-filter-autoload.py (spec #195, issues #216 and #252). Local files only."""

import importlib.util
import io
import os
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
SPEC = importlib.util.spec_from_file_location("tile_filter_autoload",
                                              os.path.join(HERE, "tile-filter-autoload.py"))
tool = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tool)

AUTOLOAD = (
    "kstuff.elf                        # kstuff-lite\n"
    "ftpsrv.elf\n"
    "PoorDS4.elf\n"
    "orbit_store.elf\n"
)
ENV = "EDEN_TILE_FILTER=inspect\nEDEN_VISIBILITY_CATALOG=/data/eglantineps5/catalog.txt\n"


class ToolTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.autoload = os.path.join(self.directory.name, "autoload.txt")
        self.env = os.path.join(self.directory.name, "env.txt")

    def tearDown(self):
        self.directory.cleanup()

    def put(self, path, text):
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)

    def get(self, path):
        with open(path, "r", encoding="utf-8", newline="") as handle:
            return handle.read()

    def run_tool(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = tool.main(list(args) + ["--autoload", self.autoload, "--env", self.env])
        return code, out.getvalue(), err.getvalue()

    def test_enable_inserts_line_before_orbit_store(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        code, _, err = self.run_tool("enable")
        self.assertEqual(code, 0)
        lines = self.get(self.autoload).splitlines()
        self.assertEqual(lines.index("tile-filter.elf"), lines.index("orbit_store.elf") - 1)
        self.assertEqual(lines[0], "kstuff.elf                        # kstuff-lite")
        env = self.get(self.env)
        self.assertIn("EDEN_TILE_FILTER=autoload\n", env)
        self.assertNotIn("EDEN_TILE_FILTER=inspect", env)
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD=1\n", env)
        self.assertIn("EDEN_VISIBILITY_APPLY=1\n", env)
        self.assertIn("EDEN_VISIBILITY_CATALOG=/data/eglantineps5/catalog.txt\n", env)
        self.assertIn("EDEN_VISIBILITY_MATRIX_FILE", err)
        self.assertIn("EDEN_VISIBILITY_CSV", err)
        self.assertNotIn("does not set EDEN_VISIBILITY_CATALOG", err)

    def test_enable_is_idempotent(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        self.run_tool("enable")
        first = (self.get(self.autoload), self.get(self.env))
        code, out, _ = self.run_tool("enable", "--check")
        self.assertEqual(code, 0)
        self.assertEqual(out.count("unchanged"), 2)
        self.run_tool("enable")
        self.assertEqual((self.get(self.autoload), self.get(self.env)), first)
        self.assertEqual(self.get(self.autoload).count("tile-filter.elf"), 1)

    def test_enable_appends_without_orbit_store_and_keeps_crlf(self):
        self.put(self.autoload, "kstuff.elf\r\nftpsrv.elf\r\n")
        self.put(self.env, "")
        self.run_tool("enable")
        self.assertEqual(self.get(self.autoload), "kstuff.elf\r\nftpsrv.elf\r\ntile-filter.elf\r\n")
        self.assertEqual(self.get(self.env),
                         "EDEN_TILE_FILTER=autoload\nEDEN_VISIBILITY_AUTOLOAD=1\nEDEN_VISIBILITY_APPLY=1\n")

    def test_enable_writes_retries(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        self.run_tool("enable", "--retries", "5")
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD_RETRIES=5\n", self.get(self.env))

    def test_retries_out_of_range_is_refused(self):
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            tool.parse_args(["enable", "--autoload", "a", "--env", "b", "--retries", "11"])
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            tool.parse_args(["enable", "--autoload", "a", "--env", "b", "--retries", "0"])

    def test_check_writes_nothing(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        code, out, _ = self.run_tool("enable", "--check")
        self.assertEqual(code, 1)
        self.assertIn("would change", out)
        self.assertEqual(self.get(self.autoload), AUTOLOAD)
        self.assertEqual(self.get(self.env), ENV)

    def test_commented_line_does_not_count(self):
        self.put(self.autoload, "# tile-filter.elf\norbit_store.elf\n")
        self.put(self.env, ENV)
        self.run_tool("enable")
        self.assertEqual(self.get(self.autoload), "# tile-filter.elf\ntile-filter.elf\norbit_store.elf\n")

    def test_disable_removes_line_and_keeps_apply(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        self.run_tool("enable")
        code, _, _ = self.run_tool("disable")
        self.assertEqual(code, 0)
        self.assertEqual(self.get(self.autoload), AUTOLOAD)
        env = self.get(self.env)
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD=0\n", env)
        self.assertIn("EDEN_VISIBILITY_APPLY=1\n", env)

    def test_enable_and_disable_remove_measurement_switches(self):
        measured = ENV + ("EDEN_VISIBILITY_MEASURE=1\n"
                          "EDEN_VISIBILITY_MEASURE_CASE=shadowmountplus-registration\n"
                          "EDEN_VISIBILITY_MEASURE_DELAY_S=30\n"
                          "EDEN_VISIBILITY_MEASURE_DETACH=1\n")
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, measured)
        self.run_tool("enable")
        env = self.get(self.env)
        for name in ("EDEN_VISIBILITY_MEASURE", "EDEN_VISIBILITY_MEASURE_CASE",
                     "EDEN_VISIBILITY_MEASURE_DELAY_S", "EDEN_VISIBILITY_MEASURE_DETACH"):
            self.assertNotIn(name, env)
        self.assertIn("EDEN_VISIBILITY_CATALOG=/data/eglantineps5/catalog.txt\n", env)
        self.put(self.env, measured)
        self.run_tool("disable")
        env = self.get(self.env)
        self.assertNotIn("EDEN_VISIBILITY_MEASURE", env)

    def test_enable_watch_writes_switch_once(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        code, _, err = self.run_tool("enable", "--watch")
        self.assertEqual(code, 0)
        env = self.get(self.env)
        self.assertIn("EDEN_TILE_FILTER=autoload\n", env)
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD_WATCH=1\n", env)
        self.assertIn("EDEN_TILE_FILTER_FETCH", err)
        self.assertNotIn("EDEN_VISIBILITY_MATRIX_FILE", err)
        first = (self.get(self.autoload), env)
        code, out, _ = self.run_tool("enable", "--watch", "--check")
        self.assertEqual(code, 0)
        self.assertEqual(out.count("unchanged"), 2)
        self.run_tool("enable", "--watch")
        self.assertEqual((self.get(self.autoload), self.get(self.env)), first)
        self.assertEqual(self.get(self.env).count("EDEN_VISIBILITY_AUTOLOAD_WATCH"), 1)

    def test_enable_without_watch_leaves_watch_switch(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        self.run_tool("enable")
        self.assertNotIn("EDEN_VISIBILITY_AUTOLOAD_WATCH", self.get(self.env))
        self.run_tool("enable", "--watch")
        self.run_tool("enable")
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD_WATCH=1\n", self.get(self.env))

    def test_enable_no_watch_writes_zero(self):
        self.put(self.autoload, AUTOLOAD)
        self.put(self.env, ENV)
        self.run_tool("enable", "--watch")
        self.run_tool("enable", "--no-watch")
        self.assertIn("EDEN_VISIBILITY_AUTOLOAD_WATCH=0\n", self.get(self.env))


if __name__ == "__main__":
    unittest.main()
