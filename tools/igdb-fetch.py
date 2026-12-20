#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches IGDB game facts and art on the Mac for the console covers folder (#220).

  tools/igdb-fetch.py --console HOST --out DIR [--upload HOST]
  tools/igdb-fetch.py GAMES_FILE --out DIR [--upload HOST] [--id TITLE=IGDB_ID ...]

The fetch runs on the Mac only. The Twitch client credential stays in the macOS Keychain
(account `eglantineps5`, services `igdb-client-id` and `igdb-client-secret`); the script reads it
with `security find-generic-password` and never prints it, writes it to a file or sends it to the
console. The console only reads the files this script copies.

The games come from the console library (--console: every `<hash>.name` file in
/data/eglantineps5/covers, read over anonymous FTP) or from GAMES_FILE (one game per line:
`<hash><TAB><title>[<TAB><igdb id>]`; `#` starts a comment). For each game the script writes
into DIR:

  <hash>.json        facts, schema igdb-facts/1 (read by headless/igdb_facts.h)
  <hash>.cover.jpg   portrait cover (t_cover_big_2x)
  <hash>.keyart.jpg  key art, or the largest screenshot (t_original)
  <hash>.logo.png    logo (t_original)
  <hash>.icon.png    icon (t_original)

A field or an image IGDB does not have is left out. The title search tries the Nintendo Switch
and Switch 2 platforms first, then all platforms, and keeps the closest name. OVERRIDES, a third
column in GAMES_FILE and --id pick an IGDB id by hand. --upload copies the written files to
/data/eglantineps5/covers on the console over anonymous FTP (port 2121).
"""
import argparse
import difflib
import ftplib
import io
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import urllib.parse
import urllib.request

ACCOUNT = "eglantineps5"
ID_SERVICE = "igdb-client-id"
SECRET_SERVICE = "igdb-client-secret"
TOKEN_URL = "https://id.twitch.tv/oauth2/token"
GAMES_URL = "https://api.igdb.com/v4/games"
IMAGE_URL = "https://images.igdb.com/igdb/image/upload/{size}/{image_id}.{ext}"
REMOTE = "/data/eglantineps5/covers"
FTP_PORT = 2121
SCHEMA = "igdb-facts/1"
MAX_FACTS_BYTES = 64 * 1024  # kMaxCacheBytes in headless/igdb_facts.h
SWITCH_PLATFORMS = "(130,508)"  # Nintendo Switch, Nintendo Switch 2
DELAY = 0.3  # IGDB allows 4 requests a second
FIELDS = ("fields name,first_release_date,platforms.name,involved_companies.developer,"
          "involved_companies.publisher,involved_companies.company.name,cover.image_id,"
          "artworks.image_id,artworks.width,artworks.height,artworks.artwork_type,"
          "screenshots.image_id,screenshots.width,screenshots.height;")
# kind -> (IGDB artwork types in preference order, file extension)
ART = {"keyart": ((2, 1, 3), "jpg"), "logo": ((7, 5, 6), "png"), "icon": ((12, 11), "png")}
# Library titles that the search does not find by name (owner confirmed, #220).
OVERRIDES = {"StarFox": 400709, "HWAoI": 338085}
HASH = re.compile(r"^[A-Za-z0-9_-]{1,64}$")


class Failure(Exception):
    pass


def http_post(url, data, headers):
    request = urllib.request.Request(url, data=data, headers=headers, method="POST")
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read()


def http_get(url):
    with urllib.request.urlopen(url, timeout=60) as response:
        return response.read()


def keychain(service):
    """The Keychain item's value. The value is returned only, never printed."""
    try:
        done = subprocess.run(
            ["security", "find-generic-password", "-s", service, "-a", ACCOUNT, "-w"],
            capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        done = None
    value = done.stdout.strip() if done is not None and done.returncode == 0 else ""
    if not value:
        raise Failure(f"the macOS Keychain has no item {service} for account {ACCOUNT} "
                      f"(security add-generic-password -s {service} -a {ACCOUNT} -w)")
    return value


class Igdb:
    def __init__(self, client_id, secret):
        self.secrets = [client_id, secret]
        self.client_id = client_id
        body = urllib.parse.urlencode({"client_id": client_id, "client_secret": secret,
                                       "grant_type": "client_credentials"}).encode()
        answer = self.call(http_post, TOKEN_URL, body, {}, "the Twitch token request")
        token = answer.get("access_token") if isinstance(answer, dict) else None
        if not isinstance(token, str) or not token:
            raise Failure("the Twitch token answer has no access_token")
        self.token = token
        self.secrets.append(token)

    def scrub(self, text):
        for secret in sorted(self.secrets, key=len, reverse=True):
            text = text.replace(secret, "***")
        return text

    def call(self, post, url, body, headers, what):
        try:
            return json.loads(post(url, body, headers))
        except Exception as error:  # noqa: BLE001 - any transport error stops the run
            raise Failure(self.scrub(f"{what} failed: {error}")) from None

    def games(self, query):
        time.sleep(DELAY)
        headers = {"Client-ID": self.client_id, "Authorization": "Bearer " + self.token}
        answer = self.call(http_post, GAMES_URL, query.encode(), headers, "the IGDB request")
        return [game for game in answer if isinstance(game, dict)] if isinstance(answer, list) else []


def normalize(text):
    return re.sub(r"[^a-z0-9]+", " ", text.lower()).strip()


def score(title, name):
    return difflib.SequenceMatcher(None, normalize(title), normalize(name)).ratio()


def find_game(igdb, title, igdb_id=None):
    """The IGDB game for a library title and its name match score, or (None, 0)."""
    if igdb_id is not None:
        found = igdb.games(f"where id = {int(igdb_id)}; {FIELDS} limit 1;")
        return (found[0], 1.0) if found else (None, 0.0)
    query = title.replace('"', "").replace("\\", "")
    found = (igdb.games(f'search "{query}"; {FIELDS} where platforms = {SWITCH_PLATFORMS}; limit 8;')
             or igdb.games(f'search "{query}"; {FIELDS} limit 8;'))
    found = [game for game in found if isinstance(game.get("name"), str)]
    if not found:
        return None, 0.0
    best = max(found, key=lambda game: score(title, game["name"]))
    return best, score(title, best["name"])


def build_facts(game, match):
    """The igdb-facts/1 object for one IGDB game. A missing field is left out."""
    facts = {"schema": SCHEMA, "source": "igdb", "igdb_id": game["id"], "title": game["name"]}
    released = game.get("first_release_date")
    if isinstance(released, int) and released > 0:
        facts["year"] = time.gmtime(released).tm_year
    companies = [c for c in game.get("involved_companies") or [] if isinstance(c, dict)]

    def names(role):
        found = []
        for company in companies:
            name = (company.get("company") or {}).get("name")
            if company.get(role) is True and isinstance(name, str) and name and name not in found:
                found.append(name)
        return ", ".join(found[:2])

    if names("developer"):
        facts["developer"] = names("developer")
    if names("publisher"):
        facts["publisher"] = names("publisher")
    platforms = []
    for platform in game.get("platforms") or []:
        name = platform.get("name") if isinstance(platform, dict) else None
        if isinstance(name, str) and name and name not in platforms:
            platforms.append(name)
    if platforms:
        facts["platforms"] = platforms
    facts["match_score"] = round(match, 2)
    return facts


def area(image):
    return (image.get("width") or 0) * (image.get("height") or 0)


def pick_art(game):
    """kind -> (image id, extension, size) for the cover and the art IGDB has."""
    picks = {}
    cover = (game.get("cover") or {}).get("image_id")
    if isinstance(cover, str) and cover:
        picks["cover"] = (cover, "jpg", "t_cover_big_2x")
    artworks = [a for a in game.get("artworks") or [] if isinstance(a, dict) and a.get("image_id")]
    for kind, (types, ext) in ART.items():
        pick = None
        for kind_type in types:
            matches = [a for a in artworks if a.get("artwork_type") == kind_type]
            if matches:
                pick = max(matches, key=area)
                break
        if pick is None and kind == "keyart":
            shots = [s for s in game.get("screenshots") or [] if isinstance(s, dict) and s.get("image_id")]
            pick = max(shots, key=area) if shots else None
        if pick is not None:
            picks[kind] = (pick["image_id"], ext, "t_original")
    return picks


def write_bytes(path, data):
    staged = path.with_name(path.name + ".tmp")
    staged.write_bytes(data)
    os.replace(staged, path)


def write_json(path, facts):
    text = json.dumps(facts, ensure_ascii=False, indent=1) + "\n"
    data = text.encode()
    if len(data) > MAX_FACTS_BYTES:
        raise Failure(f"{path.name} is larger than {MAX_FACTS_BYTES} bytes")
    write_bytes(path, data)


def read_games_file(path):
    games = []
    for number, line in enumerate(pathlib.Path(path).read_text().splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) not in (2, 3) or not HASH.match(parts[0]) or not parts[1].strip():
            raise Failure(f"{path} line {number}: expected <hash><TAB><title>[<TAB><igdb id>]")
        if len(parts) == 3 and not parts[2].strip().isdigit():
            raise Failure(f"{path} line {number}: the IGDB id is not a number")
        games.append((parts[0], parts[1].strip(), int(parts[2]) if len(parts) == 3 else None))
    return games


def connect(ftp_factory, host, port):
    client = ftp_factory()
    client.connect(host, port, timeout=60)
    client.login()
    return client


def console_games(ftp_factory, host, port):
    client = connect(ftp_factory, host, port)
    try:
        games = []
        # The console FTP server has no NLST (502), so read LIST and take the last field of each
        # line: "-rw-rw-rw- 1 1 0 12 Nov 08 20:09 a007a8cd.name". A cover name has no space.
        lines = []
        client.retrlines(f"LIST {REMOTE}", lines.append)
        for name in sorted(line.split()[-1] for line in lines if line.strip()):
            if not name.endswith(".name") or not HASH.match(name[:-5]):
                continue
            buffer = io.BytesIO()
            client.retrbinary(f"RETR {REMOTE}/{name}", buffer.write)
            title = buffer.getvalue().decode("utf-8", "replace").strip()
            if title:
                games.append((name[:-5], title, None))
        return games
    finally:
        client.close()


def upload(ftp_factory, host, port, paths):
    client = connect(ftp_factory, host, port)
    try:
        client.cwd(REMOTE)
        for path in paths:
            with open(path, "rb") as handle:
                client.storbinary(f"STOR {path.name}", handle)
    finally:
        client.close()


def fetch_game(igdb, out, game_hash, title, igdb_id):
    """Writes one game's files; returns their paths, or [] when IGDB has no match."""
    game, match = find_game(igdb, title, igdb_id)
    if game is None or not isinstance(game.get("id"), int):
        print(f"  -  {game_hash} {title!r}: IGDB has no match")
        return []
    facts = build_facts(game, match)
    written = []
    for kind, (image_id, ext, size) in pick_art(game).items():
        path = out / f"{game_hash}.{kind}.{ext}"
        url = IMAGE_URL.format(size=size, image_id=urllib.parse.quote(image_id), ext=ext)
        try:
            write_bytes(path, http_get(url))
        except Exception as error:  # noqa: BLE001 - an image is optional
            print(f"  {game_hash} {kind}: download failed: {igdb.scrub(str(error))}", file=sys.stderr)
            continue
        facts[kind] = path.name
        written.append(path)
    facts["match_score"] = facts.pop("match_score")
    path = out / f"{game_hash}.json"
    write_json(path, facts)
    written.append(path)
    print(f"{match:4.2f} {game_hash} {title!r} -> {game['name']!r} (IGDB {game['id']})")
    return written


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("games", nargs="?", help="games file: <hash><TAB><title>[<TAB><igdb id>]")
    parser.add_argument("--console", metavar="HOST", help="read the library from the console")
    parser.add_argument("--out", required=True, type=pathlib.Path, help="output folder")
    parser.add_argument("--upload", metavar="HOST", help="copy the files to the console covers folder")
    parser.add_argument("--port", type=int, default=FTP_PORT, help="console FTP port (2121)")
    parser.add_argument("--id", action="append", default=[], metavar="TITLE=IGDB_ID",
                        help="pick an IGDB id for a library title")
    args = parser.parse_args(argv)
    if (args.games is None) == (args.console is None):
        parser.error("give either a games file or --console HOST")
    return args


def main(argv=None, ftp_factory=ftplib.FTP):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    overrides = dict(OVERRIDES)
    try:
        for item in args.id:
            title, _, value = item.rpartition("=")
            if not title or not value.isdigit():
                raise Failure(f"--id {item}: expected TITLE=IGDB_ID")
            overrides[title] = int(value)
        if args.console:
            games = console_games(ftp_factory, args.console, args.port)
        else:
            games = read_games_file(args.games)
        if not games:
            raise Failure("no games to fetch")
        igdb = Igdb(keychain(ID_SERVICE), keychain(SECRET_SERVICE))
        args.out.mkdir(parents=True, exist_ok=True)
        written = []
        for game_hash, title, igdb_id in games:
            written += fetch_game(igdb, args.out, game_hash, title,
                                  igdb_id if igdb_id is not None else overrides.get(title))
        if args.upload and written:
            upload(ftp_factory, args.upload, args.port, written)
            print(f"copied {len(written)} files to {args.upload}:{REMOTE}")
    except (Failure, OSError, ftplib.Error) as error:
        print(f"igdb-fetch: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
