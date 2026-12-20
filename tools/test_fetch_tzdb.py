#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the time zone database fetch (#230).

A release build takes the tzdb tree from tools/fetch-tzdb.sh, not from a live download at CMake
configure time. A tree that is already present needs no network, and every CMake configure of the
release workflow and of the headless native build receives LICHII_TZDB_PATH.
"""

import hashlib
import http.server
import json
import os
import pathlib
import subprocess
import tempfile
import threading
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
FETCH = ROOT / "tools" / "fetch-tzdb.sh"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
NATIVE = ROOT / "tools" / "build-headless-native.sh"


VENDORED = ROOT / "Eglantine" / "externals" / "nx_tzdb" / "archive"
CPMFILE = ROOT / "Eglantine" / "cpmfile.json"


def run_against_refusing_host(extra_env):
    """Runs fetch-tzdb.sh with every download refused (HTTP 403); returns the run and the hit count."""
    hits = []

    class Refuse(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            hits.append(self.path)
            self.send_error(403)

        def log_message(self, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Refuse)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory() as scratch:
            dest = pathlib.Path(scratch, "tzdb")
            env = dict(
                os.environ,
                TZDB_ARCHIVE_URL=f"http://127.0.0.1:{server.server_port}/archive.tar.gz",
                TZDB_RETRY_SECONDS="0",
                no_proxy="127.0.0.1",
                **extra_env,
            )
            run = subprocess.run(
                ["bash", str(FETCH), str(dest)], capture_output=True, text=True, env=env, timeout=120,
            )
            has_zoneinfo = (dest / "zoneinfo").is_dir()
    finally:
        server.shutdown()
        server.server_close()
    return run, len(hits), has_zoneinfo


class FetchRetryTest(unittest.TestCase):
    def test_refused_download_is_retried_five_times(self):
        run, hits, _ = run_against_refusing_host({"TZDB_VENDORED_ARCHIVE": "/nonexistent.tar.gz"})
        self.assertNotEqual(run.returncode, 0)
        self.assertEqual(hits, 5)


class VendoredArchiveTest(unittest.TestCase):
    def test_vendored_archive_matches_the_pinned_hash(self):
        tzdb = json.loads(CPMFILE.read_text())["tzdb"]
        archive = VENDORED / tzdb["artifact"].replace("%VERSION%", tzdb["version"])
        self.assertTrue(archive.is_file(), archive)
        self.assertEqual(hashlib.sha512(archive.read_bytes()).hexdigest(), tzdb["hash"])

    def test_vendored_archive_needs_no_network(self):
        run, hits, has_zoneinfo = run_against_refusing_host({})
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(hits, 0)
        self.assertTrue(has_zoneinfo)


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
