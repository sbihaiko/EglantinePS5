#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host check of the IGDB facts cache reader on the console (#220).

The IGDB fetch runs on the Mac (tools/igdb-fetch.py, credential in the macOS Keychain). The
console only reads `<hash>.json` next to `<hash>.tga` in the covers folder. This check:

1. compiles headless/igdb_facts_check.cpp and runs it: valid, missing, malformed and oversized
   cache files, a missing field and the switch, with no network;
2. writes a cache file with tools/igdb-fetch.py against a stubbed IGDB and reads it back with the
   console reader, so both sides agree on the file shape;
3. pins the source: no network fetch, no Twitch token and no credential on the console, the
   loading screen read behind EDEN_IGDB_FACTS (read once, off by default), the README and the
   jobs that run this check and tools/test_igdb_fetch.py.
"""
import contextlib
import importlib.util
import io
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "headless" / "igdb_facts.h"
CHECK = ROOT / "headless" / "igdb_facts_check.cpp"
CPP = ROOT / "headless" / "igdb_facts.cpp"
FETCH = ROOT / "tools" / "igdb-fetch.py"
SERVICES = ROOT / "headless" / "eglantineps5" / "eden_services.cpp"
ENV = ROOT / "headless" / "game_env_file.h"
README = ROOT / "README.md"
CMAKE = ROOT / "headless" / "CMakeLists.txt"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
HOST = ROOT / "tools" / "build-headless-host.sh"
SERVICES_HPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "services.hpp"
LAUNCHER_CPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "launcher.cpp"
LAUNCHER_HPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "launcher.hpp"


def squash(text):
    return re.sub(r"\s+", " ", text)


def fail(message):
    print(f"RED: {message}")
    sys.exit(1)


if not FETCH.exists():
    fail("tools/igdb-fetch.py is missing")

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")

spec = importlib.util.spec_from_file_location("igdb_fetch", FETCH)
fetch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch)

with tempfile.TemporaryDirectory(prefix="eden-igdb-facts-") as work:
    work = pathlib.Path(work)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread",
         "-I", str(ROOT / "headless"), str(CHECK), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=180)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        fail("the igdb facts reader check failed to compile")
    env = {**os.environ, "TMPDIR": str(work)}
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=120, env=env)
    if result.returncode != 0 or "igdb facts reader PASS" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        fail(f"the igdb facts reader check failed: exit {result.returncode}")

    # The file tools/igdb-fetch.py writes is the file the console reads.
    game = {
        "id": 400709, "name": "Star Fox", "first_release_date": 1767225600,
        "involved_companies": [
            {"developer": True, "publisher": False, "company": {"name": "Nintendo EPD"}},
            {"developer": False, "publisher": True, "company": {"name": "Nintendo"}},
        ],
        "platforms": [{"name": "Nintendo Switch 2"}],
    }
    covers = work / "covers"
    covers.mkdir()
    facts = fetch.build_facts(game, 1.0)
    with contextlib.redirect_stdout(io.StringIO()):
        fetch.write_json(covers / "0a1b2c3d.json", facts)
    read = subprocess.run([str(work / "check"), str(covers / "0a1b2c3d.tga")],
                          capture_output=True, text=True, timeout=30)
    expected = ("read=1\ntitle=Star Fox\nyear=2026\ndeveloper=Nintendo EPD\npublisher=Nintendo\n"
                "platform=Nintendo Switch 2\n")
    if read.stdout != expected:
        sys.stderr.write(read.stdout + read.stderr)
        fail("the console reader does not read the file tools/igdb-fetch.py writes")

header = HEADER.read_text()
header_code = squash(header)
services = SERVICES.read_text()
services_code = squash(services)

# The console reads the cache only: no fetch, no Twitch token and no credential on the PS5.
for word in ("client_secret", "client_id", "Credential", "igdb.txt", "twitch", "Transport",
             "https://", "Prefetch", "std::thread"):
    if word.lower() in re.sub(r"//[^\n]*", "", header).lower():
        fail(f"headless/igdb_facts.h still holds the console fetch ({word})")
if CPP.exists():
    fail("headless/igdb_facts.cpp still fetches IGDB on the console")
if "igdb_facts.cpp" in CMAKE.read_text():
    fail("headless/CMakeLists.txt still compiles igdb_facts.cpp")
if "Eden::Igdb::Prefetch" in services_code or "Eden::Igdb::Stop" in services_code:
    fail("headless/eglantineps5/eden_services.cpp still starts or stops an IGDB fetch")
if "kMaxCacheBytes" not in header:
    fail("headless/igdb_facts.h does not cap the cache file size")

# The switch is read once, off by default, and uses env_file.h's spelling.
if 'kSwitch = "EDEN_IGDB_FACTS"' not in header:
    fail("headless/igdb_facts.h does not name EDEN_IGDB_FACTS")
READ_ONCE = re.compile(
    r'inline bool Enabled\(\) \{ static const bool enabled = SwitchEnabled\(std::getenv\(kSwitch\)\); '
    r'return enabled; \}')
if not READ_ONCE.search(header_code) or header_code.count("std::getenv(kSwitch)") != 1:
    fail("headless/igdb_facts.h does not read EDEN_IGDB_FACTS once, off by default")
if '"EDEN_IGDB_FACTS"' not in ENV.read_text():
    fail("headless/game_env_file.h does not list EDEN_IGDB_FACTS as read once at start")

# The loading screen reads only the cache, through the launcher's services interface.
if "virtual bool game_facts(" not in squash(SERVICES_HPP.read_text()):
    fail("headless/eglantineps5/pe/ui/services.hpp does not declare game_facts")
if "bool EdenServices::game_facts(" not in services_code:
    fail("headless/eglantineps5/eden_services.cpp does not implement game_facts")
game_facts_body = services_code.split("bool EdenServices::game_facts(", 1)[-1].split("return true; }", 1)[0]
if "Eden::Igdb::Enabled()" not in game_facts_body or "Eden::Igdb::ReadFacts(" not in game_facts_body:
    fail("EdenServices::game_facts does not read the IGDB cache behind EDEN_IGDB_FACTS")
if "launch_facts_" not in LAUNCHER_HPP.read_text():
    fail("headless/eglantineps5/pe/ui/launcher.hpp does not hold the launch facts")
launcher_code = squash(LAUNCHER_CPP.read_text())
if "services_.game_facts(cover, &launch_facts_)" not in launcher_code:
    fail("headless/eglantineps5/pe/ui/launcher.cpp does not read the facts when a game starts")
if "launch_facts_" not in launcher_code.split("void Launcher::draw_launch(", 1)[-1].split("void Launcher::draw(", 1)[0]:
    fail("headless/eglantineps5/pe/ui/launcher.cpp does not draw the facts on the loading screen")

# The README says the fetch runs on the Mac with the Keychain credential, never on the console.
readme = README.read_text()
if "EDEN_IGDB_FACTS" not in readme or "tools/igdb-fetch.py" not in readme:
    fail("README.md does not document EDEN_IGDB_FACTS and tools/igdb-fetch.py")
if "igdb.txt" in readme:
    fail("README.md still documents the igdb.txt credential file on the console")
if "Keychain" not in readme:
    fail("README.md does not say the credential stays in the macOS Keychain")

workflow = WORKFLOW.read_text()
host = HOST.read_text()
for script in ("check-igdb-facts.py", "test_igdb_fetch.py"):
    if f"python3 -B tools/{script}" not in workflow:
        fail(f".github/workflows/release.yml does not run tools/{script}")
    if f"tools/{script}" not in host:
        fail(f"tools/build-headless-host.sh does not run tools/{script}")

print("IGDB facts cache PASS: the console reads <hash>.json next to the cover (valid, missing, "
      "malformed and oversized files, missing fields), the file shape matches tools/igdb-fetch.py, "
      "the console holds no fetch and no credential, and EDEN_IGDB_FACTS is read once and off by default")
