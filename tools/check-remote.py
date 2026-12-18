#!/usr/bin/env python3
# EglantinePS5 - Host check of the download sources and the save sync without a real server.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""check-remote.py

Builds headless/remote_check.cpp with the host's C++ compiler, libcurl and OpenSSL's libcrypto
and runs it: what the download sources and the save sync need no server for, and, against
tools/romm-mock-server.py and tools/ftp-mock-server.py, the cases a real RomM and ftpsrv do not
show on demand. Their basic workings are checked against real RomM servers and ftpsrv by
tools/check-romm.py. The SMB read calls (#168) run against a Samba container (SAMBA_IMAGE, default
dperson/samba) when the Docker daemon runs; without it the SMB cases are skipped and say why.
Needs libcurl's headers (libcurl4-openssl-dev), OpenSSL's (libssl-dev) and
nlohmann/json's (nlohmann-json3-dev, or the copy Eden's build fetched), and the Lua 5.4.7 source
that `make deps` fetches into .deps, and libsmb2 5.0.0 that it fetches into .deps/libsmb2-5.0.0;
CURL_INCLUDE, JSON_INCLUDE, OPENSSL_INCLUDE, LUA_INCLUDE, SMB2_DIR, CURL_LIBRARY and
OPENSSL_LIBRARY name other places for them. Without the headers it says so and is skipped.
"""

import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADLESS = ROOT / "headless"
LUA = Path(os.environ.get("LUA_INCLUDE") or ROOT / ".deps/lua-5.4.7/src")
SAMBA_IMAGE = os.environ.get("SAMBA_IMAGE", "dperson/samba")
SMB2 = Path(os.environ.get("SMB2_DIR") or ROOT / ".deps/libsmb2-5.0.0")
SMB2_CONFIG = ROOT / "third_party/libsmb2"
REQUIRED = os.environ.get("REMOTE_CHECK_REQUIRED") == "1"
LUA_SOURCES = [
    "lapi.c", "lauxlib.c", "lbaselib.c", "lcode.c", "lctype.c", "ldebug.c", "ldo.c", "ldump.c",
    "lfunc.c", "lgc.c", "llex.c", "lmathlib.c", "lmem.c", "lobject.c", "lopcodes.c", "lparser.c",
    "lstate.c", "lstring.c", "lstrlib.c", "ltable.c", "ltablib.c", "ltm.c", "lundump.c",
    "lutf8lib.c", "lvm.c", "lzio.c",
]


def skipped(reason):
    """A check that cannot run here: a failure when REMOTE_CHECK_REQUIRED=1 (CI), else a skip."""
    print(f"check-remote: {'FAILED' if REQUIRED else 'SKIPPED'} ({reason})")
    return 1 if REQUIRED else 0


def find_json():
    """A folder holding nlohmann/json.hpp: the system's, or the copy Eden's build fetched."""
    for folder in ("/usr/include", "/usr/local/include"):
        if (Path(folder) / "nlohmann/json.hpp").exists():
            return None
    # This checkout's build cache (docs/BUILDING.md), where Eden's configure step put its packages.
    for base in [ROOT / ".deps", *sorted(Path.home().glob(".cache/ps5-eden-headless.*"))]:
        if base.is_dir():
            for header in base.glob("**/single_include/nlohmann/json.hpp"):
                return header.parent.parent
    return None


def includes_from_env(base):
    """The include flags: the given ones plus the ones the environment names."""
    includes = list(base)
    for name in ("CURL_INCLUDE", "JSON_INCLUDE", "OPENSSL_INCLUDE"):
        if os.environ.get(name):
            includes.append(f"-I{os.environ[name]}")
    return includes


def can_build(compiler, includes, source):
    probe = subprocess.run([compiler, "-x", "c++", "-std=c++20", *includes, "-fsyntax-only", "-"],
                           input=source, text=True, capture_output=True)
    return probe.returncode == 0


def build_smb2(work, c_compiler):
    """The libsmb2 objects of .deps/libsmb2-5.0.0 (the SMB client of remote/smb_read.cpp), without Kerberos."""
    objects = []
    for source in sorted((SMB2 / "lib").glob("*.c")):
        if source.name == "krb5-wrapper.c":
            continue
        objects.append(work / f"smb2-{source.stem}.o")
        subprocess.run([c_compiler, "-std=gnu99", "-w", "-fPIC", "-DHAVE_CONFIG_H", f"-I{SMB2_CONFIG}",
                        f"-I{SMB2}", f"-I{SMB2 / 'include'}", f"-I{SMB2 / 'include/smb2'}", "-c", str(source),
                        "-o", str(objects[-1])], check=True)
    return objects


def pattern(file_id, size):
    """The bytes remote_check.cpp's Pattern() makes: the same file on the host check and a server."""
    return bytes(((i * 7 + file_id) & 0xFF) for i in range(size))


def write_share(share):
    """The Samba share "games": the files of remote_check.cpp's Pattern(), the same bytes as the FTP source mock."""
    (share / "Saves").mkdir(parents=True)
    (share / "Saves" / "note.txt").write_text("saves\n")
    (share / "Alpha Game.nsp").write_bytes(pattern(5, 7000))
    (share / "Beta.xci").write_bytes(pattern(6, 300))
    (share / "big.bin").write_bytes(pattern(7, 33 * 1024 * 1024))


def write_example_games(games):
    """The folder the example HTTP directory catalog (#165) reads: a game, its update, a DLC and a subfolder."""
    games.mkdir(parents=True)
    (games / "extra").mkdir()
    (games / "Example Game [0100000000010000][v0].nsp").write_bytes(pattern(3, 10 * 1024 * 1024))
    (games / "Example Game [0100000000010800][v65536].nsp").write_bytes(pattern(4, 4567))
    (games / "Example Game [0100000000010801].nsp").write_bytes(pattern(5, 777))
    (games / "extra" / "Other Game [0100000000020000][v0].nsp").write_bytes(pattern(6, 123))
    (games / "readme.txt").write_text("not a game")


def start_samba(share):
    """Start the Samba container on a free local port. Returns (container id, port, "") or (None, None, reason)."""
    if shutil.which("docker") is None:
        return None, None, "Docker is not installed"
    if subprocess.run(["docker", "info"], capture_output=True).returncode != 0:
        return None, None, "the Docker daemon is not running"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    run = subprocess.run(["docker", "run", "-d", "-p", f"127.0.0.1:{port}:445", "-v", f"{share}:/share",
                          SAMBA_IMAGE, "-p", "-u", "reader;reader-pass", "-s", "games;/share;no;no;no;reader"],
                         capture_output=True, text=True, timeout=300)
    if run.returncode != 0:
        return None, None, f"docker run failed: {run.stderr.strip()}"
    container = run.stdout.strip()
    for _ in range(600):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return container, port, ""
        except OSError:
            time.sleep(0.1)
    subprocess.run(["docker", "rm", "-f", container], capture_output=True)
    return None, None, "the Samba container did not open port 445 within 60 s"


def main():
    compiler = os.environ.get("HOST_CXX", "c++")
    c_compiler = os.environ.get("HOST_CC", "cc")
    includes = includes_from_env([f"-I{HEADLESS}"])
    if not os.environ.get("JSON_INCLUDE") and (json := find_json()):
        includes.append(f"-I{json}")
    library = os.environ.get("CURL_LIBRARY", "-lcurl")
    openssl_library = os.environ.get("OPENSSL_LIBRARY", "-lcrypto")
    if not can_build(compiler, includes, "#include <curl/curl.h>\n"):
        return skipped("no libcurl headers: install libcurl4-openssl-dev or set CURL_INCLUDE")
    if not can_build(compiler, includes, "#include <openssl/evp.h>\n"):
        return skipped("no OpenSSL headers: install libssl-dev or set OPENSSL_INCLUDE")
    if not can_build(compiler, includes, "#include <nlohmann/json.hpp>\n"):
        return skipped("no nlohmann/json.hpp: install nlohmann-json3-dev or set JSON_INCLUDE")
    if not (LUA / "lua.hpp").exists():
        return skipped("Lua 5.4 source is missing: run tools/deps.py fetch lua, or set LUA_INCLUDE")
    if not (SMB2 / "lib/init.c").exists():
        return skipped("libsmb2 5.0.0 source is missing: run tools/deps.py fetch libsmb2, or set SMB2_DIR")
    with tempfile.TemporaryDirectory(prefix="remote-check-") as work:
        work = Path(work)
        flags = ["-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]
        http = work / "http.o"
        subprocess.run([c_compiler, *flags, "-DREMOTE_HTTP_HOST=1", *includes, "-c",
                        str(HEADLESS / "remote/http.c"), "-o", str(http)], check=True)
        # The save data's zips (remote/save_archive.cpp), with the copy of miniz the app builds.
        miniz = ROOT / "third_party/miniz"
        includes.append(f"-I{miniz}")
        miniz_objects = []
        for name in ("miniz", "miniz_tdef", "miniz_tinfl", "miniz_zip"):
            miniz_objects.append(work / f"{name}.o")
            subprocess.run([c_compiler, "-std=c11", "-O1", "-w", "-c", str(miniz / f"{name}.c"), "-o",
                            str(miniz_objects[-1])], check=True)
        # The embedded Lua 5.4 runtime (.deps/lua-5.4.7/src, tools/deps.json): its core and the libraries the sandbox
        # keeps (base, table, string, math, utf8). io, os, package, debug, loadlib and coroutine
        # are not built in.
        includes.append(f"-I{LUA}")
        lua_objects = []
        for name in LUA_SOURCES:
            lua_objects.append(work / f"lua-{name[:-2]}.o")
            subprocess.run([c_compiler, "-std=c99", "-O1", "-w", f"-I{LUA}", "-c", str(LUA / name), "-o",
                            str(lua_objects[-1])], check=True)
        includes.append(f"-I{SMB2 / 'include'}")
        includes.append(f"-I{SMB2 / 'include/smb2'}")
        smb_objects = build_smb2(work, c_compiler)
        binary = work / "remote_check"
        subprocess.run([compiler, "-std=c++20", *flags, "-fno-rtti", *includes,
                        str(HEADLESS / "remote_check.cpp"), str(HEADLESS / "remote/remote.cpp"),
                        str(HEADLESS / "remote/backends.cpp"), str(HEADLESS / "remote/ftp.cpp"),
                        str(HEADLESS / "remote/ftp_read.cpp"), str(HEADLESS / "remote/smb_read.cpp"),
                        str(HEADLESS / "remote/stream_check.cpp"),
                        str(HEADLESS / "remote/catalog.cpp"), str(HEADLESS / "remote/file_hash.cpp"),
                        str(HEADLESS / "remote/switches.cpp"),
                        str(HEADLESS / "remote/lua/lua_adapter.cpp"),
                        str(HEADLESS / "remote/http_catalog/http_adapter.cpp"),
                        str(HEADLESS / "remote/romm/romm_client.cpp"), str(HEADLESS / "remote/romm/romm_source.cpp"),
                        str(HEADLESS / "remote/romm/romm_saves.cpp"), str(HEADLESS / "remote/save_archive.cpp"),
                        str(HEADLESS / "remote/save_sync.cpp"), str(http), *map(str, miniz_objects),
                        *map(str, lua_objects), *map(str, smb_objects),
                        library, openssl_library, "-lm", "-pthread", "-o", str(binary)], check=True)
        port_file = work / "port"
        ftp_port_file = work / "ftp-port"
        catalog_port_file = work / "catalog-port"
        http_catalog_port_file = work / "http-catalog-port"
        ftp_source_port_file = work / "ftp-source-port"
        directory_port_file = work / "directory-port"
        example_games = work / "example-games"
        write_example_games(example_games)
        server = subprocess.Popen([sys.executable, str(ROOT / "tools/romm-mock-server.py"), str(port_file)])
        ftp = subprocess.Popen([sys.executable, str(ROOT / "tools/ftp-mock-server.py"), str(ftp_port_file)])
        catalog = subprocess.Popen([sys.executable, str(ROOT / "tools/catalog-test-server.py"),
                                    str(catalog_port_file)])
        directory = subprocess.Popen([sys.executable, str(ROOT / "tools/catalog-test-server.py"),
                                      str(directory_port_file), str(example_games), "5"])
        http_catalog = subprocess.Popen([sys.executable, str(ROOT / "tools/catalog-http-test-server.py"),
                                         str(http_catalog_port_file)])
        ftp_source = subprocess.Popen([sys.executable, str(ROOT / "tools/ftp-source-mock-server.py"),
                                       str(ftp_source_port_file)])
        container = None
        # Outside the temporary folder: Samba makes the share root-owned, and the runner cannot remove it.
        share = Path(tempfile.mkdtemp(prefix="smb-share-"))
        try:
            for _ in range(100):
                if all(f.exists() and f.read_text() for f in (port_file, ftp_port_file, catalog_port_file,
                                                             http_catalog_port_file, ftp_source_port_file,
                                                             directory_port_file)):
                    break
                time.sleep(0.05)
            files = work / "files"
            files.mkdir()
            url = f"http://127.0.0.1:{port_file.read_text()}"
            catalog_url = f"http://127.0.0.1:{catalog_port_file.read_text()}"
            http_catalog_url = f"http://127.0.0.1:{http_catalog_port_file.read_text()}"
            ftp_source_url = f"ftp://127.0.0.1:{ftp_source_port_file.read_text()}"
            directory_url = f"http://127.0.0.1:{directory_port_file.read_text()}/"
            write_share(share)
            container, smb_port, reason = start_samba(share)
            if container is None and REQUIRED:
                return skipped(f"the SMB source checks need Samba: {reason}")
            if container is None:
                print(f"check-remote: SMB source checks skipped ({reason}); start Docker to run them against Samba.")
            smb_url = f"smb://127.0.0.1:{smb_port}/games" if container else "-"
            env = {**os.environ, "EDEN_CATALOG_SOURCES": "1", "EDEN_REMOTE_HASH_CHECK": "1",
                   "EDEN_CATALOG_LUA_ADAPTER": "1", "EDEN_CATALOG_HTTP_ADAPTER": "1",
                   "EDEN_CATALOG_FTP_READ": "1",
                   "EDEN_CATALOG_SMB_READ": "1",
                   "EDEN_QUEUE_PICKED_FILES": "1", "EDEN_QUEUE_UPDATE_ALONE": "1",
                   "EDEN_QUEUE_DEFAULT_SOURCE": "1", "EDEN_QUEUE_PAUSE_RESUME": "1",
                   "EDEN_QUEUE_REORDER": "1", "EDEN_QUEUE_SOURCE_CHANGE": "1",
                   "EDEN_QUEUE_FINISHED": "1", "EDEN_QUEUE_SPACE_CHECK": "1",
                   "EDEN_QUEUE_SOURCE_REMOVED": "1"}
            return subprocess.run([str(binary), url, str(files), ftp_port_file.read_text(), catalog_url,
                                   ftp_source_url, smb_url, str(ROOT / "tools/catalog-examples/http-directory"),
                                   directory_url, str(example_games), http_catalog_url],
                                  timeout=240, env=env).returncode
        finally:
            if container is not None:
                subprocess.run(["docker", "rm", "-f", container], capture_output=True)
            for process in (server, ftp, catalog, directory, http_catalog, ftp_source):
                process.terminate()
                process.wait()
            shutil.rmtree(share, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
