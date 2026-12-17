#!/usr/bin/env python3
# EglantinePS5 - Host test of tools/catalog-check and the example HTTP directory catalog (#165).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_catalog_check.py

Runs tools/catalog-check against the example catalog served by python3 -m http.server, against
small catalogs that break one contract rule at a time, and against a server that sends a wrong
byte range. The tool needs the inputs of tools/check-remote.py: libcurl and OpenSSL, nlohmann/json
(JSON_INCLUDE or the copy in .deps), the Lua 5.4.7 source (LUA_INCLUDE or .deps) and libsmb2 5.0.0
(SMB2_DIR or .deps/libsmb2-5.0.0). Without an input a case is skipped and says which input is
missing.
"""

import functools
import http.server
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from contextlib import contextmanager

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/catalog-check"
EXAMPLE = ROOT / "tools/catalog-examples/http-directory"
GAME = "Example Game [0100000000010000][v0].nsp"
UPDATE = "Example Game [0100000000010800][v65536].nsp"
DLC = "Example Game [0100000000010801].nsp"
GAME_BYTES = bytes((i * 7 + 3) % 256 for i in range(9001))
UPDATE_BYTES = bytes((i * 11 + 5) % 256 for i in range(4567))
DLC_BYTES = bytes((i * 13 + 9) % 256 for i in range(777))

# The three functions of contract v1. Each test puts its own body in place of the placeholders.
TEMPLATE = """
local function list(settings)
LIST
end

local function cover(settings, game)
COVER
end

local function fetch(settings, game, file, offset, out)
FETCH
end

return { list = list, cover = cover, fetch = fetch }
"""
LIST_OK = ('return { { id = "g1", name = "Game", files = { { id = "f1", '
           'name = "Game [0100000000010000][v0].nsp", size = 4, kind = "game" } } } }')
COVER_NONE = "return nil"
FETCH_OK = "return true"


def lua(list_body=LIST_OK, cover_body=COVER_NONE, fetch_body=FETCH_OK):
    return TEMPLATE.replace("LIST", list_body).replace("COVER", cover_body).replace("FETCH", fetch_body)


def write_catalog(root, catalog_id, script, settings=None, contract=1, adapter="lua"):
    folder = root / catalog_id
    folder.mkdir(parents=True)
    if settings is None:
        settings = [
            {"key": "url", "label": "URL", "type": "url", "required": True},
            {"key": "password", "label": "Password", "type": "secret"},
        ]
    manifest = {"id": catalog_id, "name": f"Test {catalog_id}", "version": "1.0.0", "contract": contract,
                "adapter": adapter, "entry": "catalog.lua", "settings": settings}
    (folder / "manifest.json").write_text(json.dumps(manifest))
    (folder / "catalog.lua").write_text(script)
    return folder


def run_tool(folder, *settings, save_dir=None):
    command = [str(TOOL), str(folder)]
    for setting in settings:
        command += ["--set", setting]
    if save_dir is not None:
        command += ["--save-dir", str(save_dir)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=900)
    if result.returncode == 2 and "cannot build" in result.stderr:
        raise unittest.SkipTest(result.stderr.strip())
    return result


def output(result):
    return result.stdout + result.stderr


def operation_lines(result):
    return [line for line in result.stdout.splitlines() if line.split(":", 1)[0] in ("list", "cover", "fetch")]


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


@contextmanager
def plain_server(folder):
    """A folder that python3 -m http.server serves. It ignores Range, so a resume restarts at 0."""
    port = free_port()
    process = subprocess.Popen([sys.executable, "-m", "http.server", str(port), "--bind", "127.0.0.1",
                                "--directory", str(folder)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        else:
            raise RuntimeError("python3 -m http.server did not start")
        yield f"http://127.0.0.1:{port}/"
    finally:
        process.terminate()
        process.wait()


class RangeHandler(http.server.SimpleHTTPRequestHandler):
    """Serves a Range request as 206 Partial Content, as a web server with ranges does."""

    def send_head(self):
        path = self.translate_path(self.path)
        header = self.headers.get("Range")
        if os.path.isdir(path) or not header:
            return super().send_head()
        try:
            start = int(header.split("=", 1)[1].split("-", 1)[0])
        except (IndexError, ValueError):
            return super().send_head()
        handle = open(path, "rb")
        size = os.fstat(handle.fileno()).st_size
        if start >= size:
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.send_header("Content-Length", "0")
            self.end_headers()
            handle.close()
            return None
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Content-Range", f"bytes {start}-{size - 1}/{size}")
        self.send_header("Content-Length", str(size - start))
        self.end_headers()
        handle.seek(start)
        return handle

    def log_message(self, *args):
        pass


@contextmanager
def ranged_server(folder):
    handler = functools.partial(RangeHandler, directory=str(folder))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_address[1]}/"
    finally:
        server.shutdown()
        server.server_close()


def make_library(root):
    """A listing folder with one game and its update, a DLC, a subfolder game and a text file."""
    games = root / "games"
    (games / "extra").mkdir(parents=True)
    (games / GAME).write_bytes(GAME_BYTES)
    (games / UPDATE).write_bytes(UPDATE_BYTES)
    (games / DLC).write_bytes(DLC_BYTES)
    (games / "extra" / "Other Game [0100000000020000][v0].nsp").write_bytes(b"not read")
    (games / "readme.txt").write_text("not a game")
    return games


class TestExampleCatalog(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="catalog-check-test-")
        self.addCleanup(self.work.cleanup)
        self.root = pathlib.Path(self.work.name)
        self.games = make_library(self.root)
        self.saved = self.root / "saved"
        self.saved.mkdir()

    def test_example_passes_list_cover_and_fetch_on_plain_http_server(self):
        with plain_server(self.games) as base:
            result = run_tool(EXAMPLE, f"url={base}", save_dir=self.saved)
        self.assertEqual(result.returncode, 0, output(result))
        self.assertIn("manifest: pass", result.stdout)
        self.assertIn("list: pass (1 game)", result.stdout)
        self.assertIn("cover: pass", result.stdout)
        self.assertIn("fetch: pass", result.stdout)
        self.assertNotIn("Other Game", output(result))
        self.assertTrue((self.saved / GAME).exists(), output(result))
        self.assertEqual((self.saved / GAME).read_bytes(), GAME_BYTES)

    def test_example_restarts_from_byte_zero_on_plain_http_server(self):
        with plain_server(self.games) as base:
            result = run_tool(EXAMPLE, f"url={base}")
        self.assertEqual(result.returncode, 0, output(result))
        self.assertIn("fetch: pass (the catalog restarted from byte 0", result.stdout, output(result))

    def test_example_resumes_from_offset_when_server_sends_ranges(self):
        with ranged_server(self.games) as base:
            result = run_tool(EXAMPLE, f"url={base}", save_dir=self.saved)
        self.assertEqual(result.returncode, 0, output(result))
        self.assertIn("fetch: pass", result.stdout)
        self.assertNotIn("restarted", result.stdout)
        self.assertEqual((self.saved / GAME).read_bytes(), GAME_BYTES)


class TestContract(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="catalog-check-contract-")
        self.addCleanup(self.work.cleanup)
        self.root = pathlib.Path(self.work.name)

    def test_list_fails_with_a_reason_for_an_incomplete_game(self):
        cases = [
            ('return { { name = "Game", files = { { id = "f1", name = "Game.nsp", size = 4, kind = "game" } } } }',
             "has no id"),
            ('return { { id = "g1", files = { { id = "f1", name = "Game.nsp", size = 4, kind = "game" } } } }',
             "has no name"),
            ('return { { id = "g1", name = "Game", files = { { id = "f1", name = "Game.zip", size = 4, kind = "game" } } } }',
             "has no file the emulator accepts"),
            ('return { { id = "g1", name = "Game", files = { { id = "f1", name = "Game.nsp", size = 4, kind = "update" } } } }',
             "has no game file the emulator accepts"),
        ]
        for index, (list_body, reason) in enumerate(cases):
            with self.subTest(reason=reason):
                folder = write_catalog(self.root, f"incomplete-{index}", lua(list_body=list_body))
                result = run_tool(folder, "url=http://127.0.0.1:9/")
                self.assertEqual(result.returncode, 1, output(result))
                lines = result.stdout.splitlines()
                self.assertTrue(any(line.startswith("list: fail") and reason in line for line in lines),
                                output(result))

    def test_refused_manifest_gives_the_registry_reason(self):
        cases = [
            (2, "lua", "contract version not supported"),
            (1, "http", "adapter not supported in this version"),
        ]
        for contract, adapter, reason in cases:
            with self.subTest(contract=contract, adapter=adapter):
                folder = write_catalog(self.root, f"refused-{contract}-{adapter}", lua(),
                                       contract=contract, adapter=adapter)
                result = run_tool(folder)
                self.assertEqual(result.returncode, 1, output(result))
                self.assertIn(f"manifest: fail ({reason})", result.stdout)

    def test_prints_a_secret_as_asterisks_and_masks_it_in_an_error(self):
        leaking = lua(list_body='return nil, "login failed for " .. settings.password')
        folder = write_catalog(self.root, "secret", leaking)
        result = run_tool(folder, "url=http://127.0.0.1:9/", "password=hunter2")
        self.assertIn("setting: password=***", result.stdout, output(result))
        self.assertIn("list: fail", result.stdout)
        self.assertIn("***", result.stdout.split("list: fail", 1)[1])
        self.assertNotIn("hunter2", output(result))

    def test_prints_any_secret_key_as_asterisks(self):
        settings = [
            {"key": "url", "label": "URL", "type": "url", "required": True},
            {"key": "token", "label": "Token", "type": "secret"},
        ]
        leaking = lua(list_body='return nil, "token was " .. settings.token')
        folder = write_catalog(self.root, "secret-token", leaking, settings=settings)
        result = run_tool(folder, "url=http://127.0.0.1:9/", "token=s3cr3t")
        self.assertIn("setting: token=***", result.stdout, output(result))
        self.assertNotIn("s3cr3t", output(result))

    def test_a_broken_operation_fails_on_its_own_name(self):
        cases = [
            ("list", lua(list_body='return nil, "listing failed"'), "list: fail (listing failed)"),
            ("cover", lua(list_body='return { { id = "g1", name = "Game", cover = "c1", files = { { id = "f1", '
                                    'name = "Game [0100000000010000][v0].nsp", size = 4, kind = "game" } } } }',
                           cover_body='return nil, "no picture"'), "cover: fail"),
            ("fetch", lua(fetch_body='return nil, "stream refused"'), "fetch: fail (stream refused)"),
        ]
        for index, (named, script, expected) in enumerate(cases):
            with self.subTest(operation=named):
                folder = write_catalog(self.root, f"broken-{named}-{index}", script)
                result = run_tool(folder, "url=http://127.0.0.1:9/")
                self.assertEqual(result.returncode, 1, output(result))
                lines = result.stdout.splitlines()
                self.assertTrue(any(line.startswith(expected) for line in lines), output(result))
                failing = [line.split(":", 1)[0] for line in operation_lines(result) if ": fail" in line]
                self.assertTrue(failing and failing[0] == named, output(result))

    def test_fetch_fails_when_the_offset_range_does_not_equal_the_full_file(self):
        full = GAME_BYTES

        class WrongRangeHandler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def do_GET(self):
                header = self.headers.get("Range", "")
                if header.startswith("bytes="):
                    start = int(header.split("=", 1)[1].split("-", 1)[0])
                    body = bytes(((i * 13 + 9) & 0xFF) for i in range(len(full) - start))
                    self.send_response(206)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Range", f"bytes {start}-{len(full) - 1}/{len(full)}")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(full)))
                self.end_headers()
                self.wfile.write(full)

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), WrongRangeHandler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base = f"http://127.0.0.1:{server.server_address[1]}"
            script = lua(
                list_body=('return { { id = "g1", name = "Game", files = { { id = "file", '
                           'name = "Game.nsp", size = ' + str(len(full)) + ', kind = "game" } } } }'),
                fetch_body=('local status, body = http.get(settings.url .. "/file", { offset = offset, to = out })\n'
                            'if not status then return nil, body end\n'
                            'return true'))
            folder = write_catalog(self.root, "wrong-range", script)
            result = run_tool(folder, f"url={base}")
            self.assertEqual(result.returncode, 1, output(result))
            self.assertIn("fetch: fail (the bytes from the offset do not equal the same range of the full file)",
                          result.stdout, output(result))
        finally:
            server.shutdown()
            server.server_close()


class TestExitCodes(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix="catalog-check-exit-")
        self.addCleanup(self.work.cleanup)
        self.root = pathlib.Path(self.work.name)

    def test_exit_zero_when_every_operation_passes(self):
        games = make_library(self.root)
        with plain_server(games) as base:
            result = run_tool(EXAMPLE, f"url={base}")
        self.assertEqual(result.returncode, 0, output(result))

    def test_exit_one_when_an_operation_fails(self):
        folder = write_catalog(self.root, "exit-one", lua(fetch_body='return nil, "stream refused"'))
        result = run_tool(folder, "url=http://127.0.0.1:9/")
        self.assertEqual(result.returncode, 1, output(result))

    def test_exit_one_when_the_manifest_is_refused(self):
        folder = write_catalog(self.root, "exit-refused", lua(), contract=2)
        result = run_tool(folder)
        self.assertEqual(result.returncode, 1, output(result))

    def test_exit_two_for_bad_arguments(self):
        missing = subprocess.run([str(TOOL)], capture_output=True, text=True, timeout=900)
        if missing.returncode == 2 and "cannot build" in missing.stderr:
            raise unittest.SkipTest(missing.stderr.strip())
        self.assertEqual(missing.returncode, 2, output(missing))
        bad = run_tool(EXAMPLE, "url")
        self.assertEqual(bad.returncode, 2, output(bad))

    def test_exit_one_when_a_required_setting_is_missing(self):
        folder = write_catalog(self.root, "missing-setting", lua())
        result = run_tool(folder)
        self.assertEqual(result.returncode, 1, output(result))
        self.assertIn('Setting "url" is required', output(result))


if __name__ == "__main__":
    unittest.main(verbosity=2)
