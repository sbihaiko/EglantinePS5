#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the IGDB facts cache next to the cover (#220).

The pure cache and fetch code in headless/igdb_facts.h is compiled and run against a stubbed
IGDB: it checks the cache format, absent missing fields, no credential in a log or the cache, and
a game start that never waits on the network. The source check pins the EDEN_IGDB_FACTS switch
(read once, off by default), the credential file, the launcher wiring, the native source list,
the README and the jobs that run this check.
"""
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
SERVICES = ROOT / "headless" / "eglantineps5" / "eden_services.cpp"
ENV = ROOT / "headless" / "game_env_file.h"
README = ROOT / "README.md"
CMAKE = ROOT / "headless" / "CMakeLists.txt"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
HOST = ROOT / "tools" / "build-headless-host.sh"


def squash(text):
    return re.sub(r"\s+", " ", text)


if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-igdb-facts-") as work:
    work = pathlib.Path(work)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread",
         "-I", str(ROOT / "headless"), str(CHECK), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=180)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("igdb facts check failed to compile")
    env = {**os.environ, "TMPDIR": str(work)}
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=120, env=env)
    if result.returncode != 0 or "igdb facts cache PASS" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"igdb facts check failed: exit {result.returncode}")

header = HEADER.read_text()
header_code = squash(header)
services = SERVICES.read_text()
services_code = squash(services)

# The switch is read once, off by default, and uses env_file.h's spelling.
if 'kSwitch = "EDEN_IGDB_FACTS"' not in header:
    sys.exit("headless/igdb_facts.h does not name EDEN_IGDB_FACTS")
READ_ONCE = re.compile(
    r'inline bool Enabled\(\) \{ static const bool enabled = SwitchEnabled\(std::getenv\(kSwitch\)\); '
    r'return enabled; \}')
if not READ_ONCE.search(header_code):
    sys.exit("headless/igdb_facts.h does not read EDEN_IGDB_FACTS once, off by default")
if header_code.count("std::getenv(kSwitch)") != 1:
    sys.exit("EDEN_IGDB_FACTS is read more than once in headless/igdb_facts.h")

# The credential is read from its own file, never from env.txt (whose lines main prints).
if 'kCredentialFile = "igdb.txt"' not in header:
    sys.exit("headless/igdb_facts.h does not name the igdb.txt credential file")
if "EDEN_IGDB_CLIENT" in header or (CPP.exists() and "EDEN_IGDB_CLIENT" in CPP.read_text()):
    sys.exit("the IGDB credential is read from the environment, which main logs")
if not CPP.exists():
    sys.exit("headless/igdb_facts.cpp is missing")
cpp = CPP.read_text()
if '#include "igdb_facts.h"' not in cpp:
    sys.exit("headless/igdb_facts.cpp does not include igdb_facts.h")
if "void Prefetch(const std::vector<Job>& jobs)" not in squash(cpp):
    sys.exit("headless/igdb_facts.cpp does not define Prefetch")
if "void Stop()" not in cpp:
    sys.exit("headless/igdb_facts.cpp does not define Stop")
if "ReadCredentials(Eden::ConfigFile(kCredentialFile))" not in squash(cpp):
    sys.exit("headless/igdb_facts.cpp does not read the credential file from the config folder")
if 'Eden::Report("igdb"' not in squash(cpp):
    sys.exit("headless/igdb_facts.cpp does not send its log lines through Eden::Report")
if "getenv" in cpp:
    sys.exit("headless/igdb_facts.cpp reads the environment")

# The launcher queues fetches and stops them without waiting when a game starts or the app closes.
if '#include "igdb_facts.h"' not in services:
    sys.exit("headless/eglantineps5/eden_services.cpp does not include igdb_facts.h")
if "Eden::Igdb::Prefetch(" not in services_code:
    sys.exit("headless/eglantineps5/eden_services.cpp does not prefetch IGDB facts")
if "Eden::Igdb::Stop();" not in services_code:
    sys.exit("headless/eglantineps5/eden_services.cpp does not stop IGDB prefetch without waiting")
DESTRUCTOR = "EdenServices::~EdenServices() { Eden::Igdb::Stop();"
if DESTRUCTOR not in services_code:
    sys.exit("EdenServices::~EdenServices does not stop IGDB prefetch first")
WILL_PLAY = "void EdenServices::will_play(const std::string& file) { Eden::Igdb::Stop();"
if WILL_PLAY not in services_code:
    sys.exit("EdenServices::will_play does not stop IGDB prefetch without waiting")

if '"EDEN_IGDB_FACTS"' not in ENV.read_text():
    sys.exit("headless/game_env_file.h does not list EDEN_IGDB_FACTS as read once at start")
if "EDEN_IGDB_FACTS" not in README.read_text():
    sys.exit("README.md does not document EDEN_IGDB_FACTS")
if "igdb.txt" not in README.read_text():
    sys.exit("README.md does not document the igdb.txt credential file")
if "igdb_facts.cpp" not in CMAKE.read_text():
    sys.exit("headless/CMakeLists.txt does not compile igdb_facts.cpp in the launcher")
if "python3 -B tools/check-igdb-facts.py" not in WORKFLOW.read_text():
    sys.exit(".github/workflows/release.yml does not run check-igdb-facts.py")
if "tools/check-igdb-facts.py" not in HOST.read_text():
    sys.exit("tools/build-headless-host.sh does not run check-igdb-facts.py")

# The loading screen reads only the cache, through the launcher's services interface.
SERVICES_HPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "services.hpp"
LAUNCHER_CPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "launcher.cpp"
LAUNCHER_HPP = ROOT / "headless" / "eglantineps5" / "pe" / "ui" / "launcher.hpp"
if "virtual bool game_facts(" not in squash(SERVICES_HPP.read_text()):
    sys.exit("headless/eglantineps5/pe/ui/services.hpp does not declare game_facts")
if "bool EdenServices::game_facts(" not in squash(services_code):
    sys.exit("headless/eglantineps5/eden_services.cpp does not implement game_facts")
game_facts_body = services_code.split("bool EdenServices::game_facts(", 1)[-1].split("}", 1)[0]
if "Eden::Igdb::Enabled()" not in game_facts_body or "Eden::Igdb::ReadFacts(" not in game_facts_body:
    sys.exit("EdenServices::game_facts does not read the IGDB cache behind EDEN_IGDB_FACTS")
if "Prefetch(" in game_facts_body or "Eden::Igdb::Stop" in game_facts_body:
    sys.exit("EdenServices::game_facts starts or stops the network fetch")
if "launch_facts_" not in LAUNCHER_HPP.read_text():
    sys.exit("headless/eglantineps5/pe/ui/launcher.hpp does not hold the launch facts")
launcher_code = squash(LAUNCHER_CPP.read_text())
if "services_.game_facts(cover, &launch_facts_)" not in launcher_code:
    sys.exit("headless/eglantineps5/pe/ui/launcher.cpp does not read the facts when a game starts")
if "launch_facts_" not in launcher_code.split("void Launcher::draw_launch(", 1)[-1].split("void Launcher::draw(", 1)[0]:
    sys.exit("headless/eglantineps5/pe/ui/launcher.cpp does not draw the facts on the loading screen")

print("IGDB facts cache PASS: year, developer, publisher, platforms and portrait cover are cached "
      "next to the cover, missing fields stay absent, the credential stays out of logs and cache, "
      "a game start never waits on the network, and EDEN_IGDB_FACTS is read once and off by default")
