#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the pinned-zlib seed in tools/deps.py (#92).

The seed reads the version, the hash and the URL from the dependency's own setup script and
writes the archive the script looks for. It never installs bytes that fail the script's hash,
and it never invents a pin the script does not carry.
"""

import hashlib
import importlib.util
import io
import pathlib
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("deps", HERE / "deps.py")
deps = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(deps)

SCRIPT = """#!/usr/bin/env bash
set -euo pipefail
zlib_version="9.9.9"
zlib_url="https://example.invalid/zlib-9.9.9.tar.gz"
zlib_hash="REPLACED"
"""

BYTES = b"the pinned bytes"
GOOD = hashlib.sha256(BYTES).hexdigest()


def answer(data):
    def opener(url, timeout=None):
        return io.BytesIO(data)
    return opener


def refuse(url, timeout=None):
    raise OSError("no route to host")


class PinnedZlib(unittest.TestCase):
    def boilerplate(self, digest):
        root = pathlib.Path(tempfile.mkdtemp())
        (root / "tools").mkdir()
        (root / "tools" / "setup-native-dependencies.sh").write_text(
            SCRIPT.replace("REPLACED", digest))
        return root

    def test_reads_the_pin_from_the_script(self):
        root = self.boilerplate(GOOD)
        self.assertEqual(deps.pinned_zlib(root / "tools" / "setup-native-dependencies.sh"),
                         ("9.9.9", GOOD, "https://example.invalid/zlib-9.9.9.tar.gz"))

    def test_a_script_without_a_pin_answers_none(self):
        root = self.boilerplate(GOOD)
        script = root / "tools" / "setup-native-dependencies.sh"
        script.write_text("#!/bin/sh\n")
        self.assertIsNone(deps.pinned_zlib(script))

    def test_a_missing_script_answers_none(self):
        self.assertIsNone(deps.pinned_zlib(pathlib.Path("/nonexistent/setup.sh")))

    def test_seeds_the_archive_the_script_looks_for(self):
        root = self.boilerplate(GOOD)
        self.assertTrue(deps.seed_pinned_zlib(root, opener=answer(BYTES)))
        archive = root / ".deps" / "native" / "zlib" / "zlib-9.9.9.tar.gz"
        self.assertEqual(archive.read_bytes(), BYTES)

    def test_refuses_bytes_that_fail_the_pin(self):
        root = self.boilerplate(GOOD)
        self.assertFalse(deps.seed_pinned_zlib(root, opener=answer(b"an error page")))
        self.assertFalse((root / ".deps" / "native" / "zlib" / "zlib-9.9.9.tar.gz").exists())

    def test_a_mirror_that_does_not_answer_is_passed_over(self):
        root = self.boilerplate(GOOD)
        self.assertFalse(deps.seed_pinned_zlib(root, opener=refuse))

    def test_no_pin_means_no_seed(self):
        root = self.boilerplate(GOOD)
        (root / "tools" / "setup-native-dependencies.sh").write_text("#!/bin/sh\n")
        self.assertFalse(deps.seed_pinned_zlib(root, opener=answer(BYTES)))


class RadvZlib(unittest.TestCase):
    def boilerplate(self, digest=GOOD):
        root = pathlib.Path(tempfile.mkdtemp())
        (root / "tools").mkdir()
        (root / "tools" / "setup-native-dependencies.sh").write_text(
            SCRIPT.replace("REPLACED", digest))
        return root

    def archive(self, root):
        return root / ".deps" / "native" / "zlib" / "zlib-9.9.9.tar.gz"

    def test_a_ready_archive_is_not_downloaded_again(self):
        root = self.boilerplate()
        archive = self.archive(root)
        archive.parent.mkdir(parents=True)
        archive.write_bytes(BYTES)
        self.assertTrue(deps.seed_radv_zlib(root, opener=refuse))
        self.assertEqual(archive.read_bytes(), BYTES)

    def test_a_missing_archive_is_seeded_before_setup(self):
        root = self.boilerplate()
        self.assertTrue(deps.seed_radv_zlib(root, opener=answer(BYTES)))
        self.assertEqual(self.archive(root).read_bytes(), BYTES)

    def test_an_archive_with_a_wrong_hash_is_replaced(self):
        root = self.boilerplate()
        archive = self.archive(root)
        archive.parent.mkdir(parents=True)
        archive.write_bytes(b"an error page")
        self.assertTrue(deps.seed_radv_zlib(root, opener=answer(BYTES)))
        self.assertEqual(archive.read_bytes(), BYTES)

    def test_a_missing_archive_with_no_source_fails(self):
        root = self.boilerplate()
        self.assertFalse(deps.seed_radv_zlib(root, opener=refuse))
        self.assertFalse(self.archive(root).exists())

    def test_no_pin_needs_no_seed(self):
        root = self.boilerplate()
        (root / "tools" / "setup-native-dependencies.sh").write_text("#!/bin/sh\n")
        self.assertTrue(deps.seed_radv_zlib(root, opener=refuse))


if __name__ == "__main__":
    unittest.main()
