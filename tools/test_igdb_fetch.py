#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of tools/igdb-fetch.py (#220).

The fetch runs on the Mac. It reads the Twitch client credential from the macOS Keychain, asks
IGDB for each game's facts and art, writes `<hash>.json` and the images, and can copy them to the
console covers folder over FTP. Here IGDB, the image host, the Keychain (a fake `security` on
PATH) and the console FTP server are all stubs, so the test needs no network and no credential.
It covers the file shape, a missing field, title matching with the Switch platforms first, the
manual IGDB id overrides, the art picks, the game lists, the upload, and that the credential and
the token never reach the output or the files.
"""
import contextlib
import importlib.util
import ftplib
import io
import json
import os
import pathlib
import stat
import sys
import tempfile
import unittest
import urllib.parse

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools" / "igdb-fetch.py"

CLIENT_ID = "fake-client-id-7Q"
SECRET = "fake-client-secret-9Z"
TOKEN = "fake-access-token-3T"


def load():
    spec = importlib.util.spec_from_file_location("igdb_fetch", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


GAMES = {
    "Test Game": [
        {"id": 11, "name": "Test Game Deluxe", "first_release_date": 1483228800},
        {"id": 10, "name": "Test Game", "first_release_date": 1483228800,
         "involved_companies": [
             {"developer": True, "publisher": False, "company": {"name": "Dev Studio"}},
             {"developer": False, "publisher": True, "company": {"name": "Pub House"}}],
         "platforms": [{"name": "Nintendo Switch"}, {"name": "PC"}],
         "cover": {"image_id": "co10"},
         "artworks": [
             {"image_id": "ar_small", "artwork_type": 2, "width": 100, "height": 100},
             {"image_id": "ar_big", "artwork_type": 2, "width": 1920, "height": 1080},
             {"image_id": "logo1", "artwork_type": 7, "width": 400, "height": 200}],
         "screenshots": [{"image_id": "sc1", "width": 1280, "height": 720}]},
    ],
    "Bare Game": [{"id": 20, "name": "Bare Game"}],
    "Shots Only": [{"id": 30, "name": "Shots Only",
                    "screenshots": [{"image_id": "sc_a", "width": 10, "height": 10},
                                    {"image_id": "sc_b", "width": 1280, "height": 720}]}],
}
BY_ID = {400709: {"id": 400709, "name": "Star Fox", "first_release_date": 1767225600,
                  "platforms": [{"name": "Nintendo Switch 2"}]}}


class FakeIgdb:
    """Answers the Twitch token request and the IGDB games queries; records every request."""

    def __init__(self, platform_hits=True):
        self.posts = []
        self.gets = []
        self.platform_hits = platform_hits

    def post(self, url, data, headers):
        self.posts.append((url, data, dict(headers)))
        if url == "https://id.twitch.tv/oauth2/token":
            form = urllib.parse.parse_qs(data.decode())
            assert form == {"client_id": [CLIENT_ID], "client_secret": [SECRET],
                            "grant_type": ["client_credentials"]}, form
            return json.dumps({"access_token": TOKEN, "expires_in": 5000000}).encode()
        assert url == "https://api.igdb.com/v4/games", url
        assert headers.get("Client-ID") == CLIENT_ID
        assert headers.get("Authorization") == "Bearer " + TOKEN
        body = data.decode()
        if body.startswith("where id = "):
            game_id = int(body.split("=", 1)[1].split(";", 1)[0])
            return json.dumps([BY_ID[game_id]] if game_id in BY_ID else []).encode()
        title = body.split('"', 2)[1]
        if "where platforms = (130,508)" in body and not self.platform_hits:
            return b"[]"
        return json.dumps(GAMES.get(title, [])).encode()

    def get(self, url):
        self.gets.append(url)
        return b"IMG:" + url.encode()


class FakeFtp:
    """An anonymous FTP server with one folder tree in memory."""

    instances = []

    def __init__(self, files=None):
        self.files = dict(files or {})
        self.cwd_path = "/"
        self.logged_in = False
        FakeFtp.instances.append(self)

    def __call__(self):
        return self

    def connect(self, host, port, timeout=None):
        self.host, self.port = host, port

    def login(self, *args):
        assert args == (), "the console FTP login is anonymous"
        self.logged_in = True

    def cwd(self, path):
        self.cwd_path = path

    def nlst(self, path=None):
        # The console FTP server (port 2121) has no NLST.
        raise ftplib.error_perm("502 Command not recognized")

    def retrlines(self, command, callback):
        # LIST in the console's format: "-rw-rw-rw- 1 1 0 12 Nov 08 20:09 a007a8cd.name".
        verb, _, path = command.partition(" ")
        assert verb == "LIST", command
        folder = path or self.cwd_path
        for name, data in self.files.items():
            if name.rsplit("/", 1)[0] == folder:
                callback(f"-rw-rw-rw- 1 1 0 {len(data)} Nov 08 20:09 {name.rsplit('/', 1)[1]}")

    def retrbinary(self, command, callback):
        name = command.split(" ", 1)[1]
        callback(self.files[name if name.startswith("/") else self.cwd_path + "/" + name])

    def storbinary(self, command, handle):
        name = command.split(" ", 1)[1]
        self.files[self.cwd_path + "/" + name] = handle.read()

    def quit(self):
        pass

    def close(self):
        pass


class IgdbFetch(unittest.TestCase):
    def setUp(self):
        self.module = load()
        self.temp = tempfile.TemporaryDirectory(prefix="igdb-fetch-test-")
        self.dir = pathlib.Path(self.temp.name)
        self.out = self.dir / "out"
        self.fake = FakeIgdb()
        self.module.http_post = self.fake.post
        self.module.http_get = self.fake.get
        self.module.DELAY = 0
        self.bin = self.dir / "bin"
        self.bin.mkdir()
        self.security_log = self.dir / "security.log"
        security = self.bin / "security"
        security.write_text(
            "#!/bin/sh\n"
            f'echo "$@" >> "{self.security_log}"\n'
            'case "$*" in\n'
            f'  *"-s igdb-client-id -a eglantineps5 -w"*) echo "{CLIENT_ID}" ;;\n'
            f'  *"-s igdb-client-secret -a eglantineps5 -w"*) echo "{SECRET}" ;;\n'
            '  *) echo "security: SecKeychainSearchCopyNext: not found" >&2; exit 44 ;;\n'
            "esac\n")
        security.chmod(security.stat().st_mode | stat.S_IXUSR)
        self.path = os.environ["PATH"]
        os.environ["PATH"] = f"{self.bin}{os.pathsep}{self.path}"
        FakeFtp.instances = []

    def tearDown(self):
        os.environ["PATH"] = self.path
        self.temp.cleanup()

    def games_file(self, text):
        path = self.dir / "games.txt"
        path.write_text(text)
        return str(path)

    def run_main(self, *args, ftp=None):
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            try:
                code = self.module.main(list(args), ftp_factory=ftp or FakeFtp())
            except SystemExit as error:
                code = error.code
        return code, stdout.getvalue(), stderr.getvalue()

    def assert_no_secret(self, *texts):
        for root, _, files in os.walk(self.out):
            for name in files:
                texts += ((pathlib.Path(root) / name).read_bytes().decode("utf-8", "replace"),)
        for text in texts:
            for secret in (CLIENT_ID, SECRET, TOKEN):
                self.assertNotIn(secret, text)

    def test_reads_the_credential_from_the_keychain(self):
        code, out, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        calls = self.security_log.read_text().splitlines()
        self.assertEqual(sorted(calls), sorted([
            "find-generic-password -s igdb-client-id -a eglantineps5 -w",
            "find-generic-password -s igdb-client-secret -a eglantineps5 -w"]))
        self.assert_no_secret(out, err)
        token_posts = [p for p in self.fake.posts if "twitch" in p[0]]
        self.assertEqual(len(token_posts), 1, "one token for the whole run")

    def test_writes_the_facts_next_to_the_cover_with_art(self):
        code, out, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        facts = json.loads((self.out / "0a1b2c3d.json").read_text())
        self.assertEqual(facts, {
            "schema": "igdb-facts/1", "source": "igdb", "igdb_id": 10, "title": "Test Game",
            "year": 2017, "developer": "Dev Studio", "publisher": "Pub House",
            "platforms": ["Nintendo Switch", "PC"], "cover": "0a1b2c3d.cover.jpg",
            "keyart": "0a1b2c3d.keyart.jpg", "logo": "0a1b2c3d.logo.png", "match_score": 1.0})
        self.assertEqual((self.out / "0a1b2c3d.cover.jpg").read_bytes(),
                         b"IMG:https://images.igdb.com/igdb/image/upload/t_cover_big_2x/co10.jpg")
        self.assertEqual((self.out / "0a1b2c3d.keyart.jpg").read_bytes(),
                         b"IMG:https://images.igdb.com/igdb/image/upload/t_original/ar_big.jpg")
        self.assertEqual((self.out / "0a1b2c3d.logo.png").read_bytes(),
                         b"IMG:https://images.igdb.com/igdb/image/upload/t_original/logo1.png")
        self.assertFalse((self.out / "0a1b2c3d.icon.png").exists())
        self.assertLessEqual((self.out / "0a1b2c3d.json").stat().st_size, self.module.MAX_FACTS_BYTES)
        self.assert_no_secret(out, err)

    def test_a_missing_field_is_absent(self):
        code, _, err = self.run_main(self.games_file("11111111\tBare Game\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        facts = json.loads((self.out / "11111111.json").read_text())
        self.assertEqual(facts, {"schema": "igdb-facts/1", "source": "igdb", "igdb_id": 20,
                                 "title": "Bare Game", "match_score": 1.0})
        self.assertEqual(list(self.out.glob("11111111.*")), [self.out / "11111111.json"])

    def test_keyart_falls_back_to_the_biggest_screenshot(self):
        code, _, err = self.run_main(self.games_file("22222222\tShots Only\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads((self.out / "22222222.json").read_text())["keyart"], "22222222.keyart.jpg")
        self.assertIn("https://images.igdb.com/igdb/image/upload/t_original/sc_b.jpg", self.fake.gets)

    def test_searches_the_switch_platforms_first_then_all(self):
        self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        queries = [p[1].decode() for p in self.fake.posts if "igdb.com" in p[0]]
        self.assertIn("where platforms = (130,508);", queries[0])
        self.assertEqual(len(queries), 1)
        self.fake = FakeIgdb(platform_hits=False)
        self.module.http_post = self.fake.post
        code, _, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        queries = [p[1].decode() for p in self.fake.posts if "igdb.com" in p[0]]
        self.assertEqual(len(queries), 2)
        self.assertNotIn("where platforms", queries[1])

    def test_manual_overrides_pick_the_igdb_id(self):
        self.assertEqual(self.module.OVERRIDES["StarFox"], 400709)
        self.assertEqual(self.module.OVERRIDES["HWAoI"], 338085)
        code, _, err = self.run_main(self.games_file("33333333\tStarFox\n"), "--out", str(self.out))
        self.assertEqual(code, 0, err)
        queries = [p[1].decode() for p in self.fake.posts if "igdb.com" in p[0]]
        self.assertTrue(queries[0].startswith("where id = 400709;"), queries)
        facts = json.loads((self.out / "33333333.json").read_text())
        self.assertEqual((facts["igdb_id"], facts["title"], facts["year"]), (400709, "Star Fox", 2026))
        # A third column in the list and --id on the command line pick an id too.
        self.run_main(self.games_file("44444444\tAnything\t400709\n"), "--out", str(self.out))
        self.assertEqual(json.loads((self.out / "44444444.json").read_text())["igdb_id"], 400709)
        self.run_main(self.games_file("55555555\tOther\n"), "--out", str(self.out), "--id", "Other=400709")
        self.assertEqual(json.loads((self.out / "55555555.json").read_text())["igdb_id"], 400709)

    def test_a_game_igdb_does_not_find_writes_nothing(self):
        code, out, err = self.run_main(self.games_file("66666666\tNo Such Game\n0a1b2c3d\tTest Game\n"),
                                       "--out", str(self.out))
        self.assertEqual(code, 0, err)
        self.assertFalse((self.out / "66666666.json").exists())
        self.assertTrue((self.out / "0a1b2c3d.json").exists())
        self.assertIn("No Such Game", out + err)

    def test_the_games_list_refuses_a_bad_hash(self):
        code, _, err = self.run_main(self.games_file("../evil\tTest Game\n"), "--out", str(self.out))
        self.assertNotEqual(code, 0)
        self.assertIn("line 1", err)
        self.assertFalse(self.out.exists() and any(self.out.iterdir()))
        self.assertEqual(self.fake.posts, [], "a bad list never reaches the network")

    def test_a_missing_keychain_item_stops_before_the_network(self):
        (self.bin / "security").write_text("#!/bin/sh\necho 'not found' >&2\nexit 44\n")
        code, out, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        self.assertNotEqual(code, 0)
        self.assertIn("igdb-client-id", err)
        self.assertIn("Keychain", err)
        self.assertEqual(self.fake.posts, [])

    def test_an_http_error_never_shows_the_credential(self):
        def broken(url, data, headers):
            raise OSError(f"boom {url} {data!r} {headers}")
        self.module.http_post = broken
        code, out, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out))
        self.assertNotEqual(code, 0)
        self.assert_no_secret(out, err)

    def test_reads_the_library_from_the_console(self):
        ftp = FakeFtp({
            "/data/eglantineps5/covers/0a1b2c3d.name": "Test Game\n".encode(),
            "/data/eglantineps5/covers/0a1b2c3d.tga": b"TGA",
            "/data/eglantineps5/covers/33333333.name": b"StarFox",
            "/data/eglantineps5/covers/remote-x-y.tga": b"TGA",
        })
        code, _, err = self.run_main("--console", "192.0.2.7", "--out", str(self.out), ftp=ftp)
        self.assertEqual(code, 0, err)
        self.assertEqual((ftp.host, ftp.port), ("192.0.2.7", 2121))
        self.assertTrue((self.out / "0a1b2c3d.json").exists())
        self.assertTrue((self.out / "33333333.json").exists())

    def test_uploads_to_the_console_covers_folder(self):
        ftp = FakeFtp()
        code, _, err = self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out),
                                     "--upload", "192.0.2.9", ftp=ftp)
        self.assertEqual(code, 0, err)
        self.assertTrue(ftp.logged_in)
        self.assertEqual((ftp.host, ftp.port), ("192.0.2.9", 2121))
        uploaded = sorted(name for name in ftp.files)
        self.assertEqual(uploaded, [
            "/data/eglantineps5/covers/0a1b2c3d.cover.jpg",
            "/data/eglantineps5/covers/0a1b2c3d.json",
            "/data/eglantineps5/covers/0a1b2c3d.keyart.jpg",
            "/data/eglantineps5/covers/0a1b2c3d.logo.png"])
        self.assertEqual(ftp.files["/data/eglantineps5/covers/0a1b2c3d.json"],
                         (self.out / "0a1b2c3d.json").read_bytes())

    def test_no_upload_without_the_option(self):
        ftp = FakeFtp()
        self.run_main(self.games_file("0a1b2c3d\tTest Game\n"), "--out", str(self.out), ftp=ftp)
        self.assertEqual(ftp.files, {})

    def test_needs_one_game_source(self):
        code, _, _ = self.run_main("--out", str(self.out))
        self.assertNotEqual(code, 0)


if __name__ == "__main__":
    unittest.main(verbosity=1)
