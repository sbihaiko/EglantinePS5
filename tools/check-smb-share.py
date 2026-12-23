#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host check of the SMB share catalog example and its trace switch (#180).

The Mac script starts a Samba share and the PS5 reads one file from it through a Lua catalog
that calls smb.list and smb.read. This check pins the shipped example catalog against the
contract v1 manifest rules, pins the smb.list/smb.read calls and log lines in the Lua script,
pins the EDEN_CATALOG_SMB_TRACE switch (read once at start, default off) and its trace lines in
headless/remote/smb_read.cpp, and checks that the docs name the real sources.json path and the CI
workflow names the setup commands.
"""

import ast
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
SCRIPT = TOOLS / "start-samba-share.py"
SCRIPT_TEST = TOOLS / "test_start_samba_share.py"
CATALOG_DIR = TOOLS / "catalog-examples" / "smb-share"
MANIFEST = CATALOG_DIR / "manifest.json"
CATALOG_LUA = CATALOG_DIR / "catalog.lua"
SWITCHES_H = ROOT / "headless" / "remote" / "switches.h"
SWITCHES_CPP = ROOT / "headless" / "remote" / "switches.cpp"
SMB_READ = ROOT / "headless" / "remote" / "smb_read.cpp"
ENV_FILE = ROOT / "headless" / "game_env_file.h"
SERVICES = ROOT / "headless" / "eglantineps5" / "eden_services.cpp"
README = ROOT / "README.md"
DOC = ROOT / "docs" / "SMB-SHARE.md"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"


def squash(text):
    return re.sub(r"\s+", " ", text)


def fail(message):
    print(f"FAIL: {message}")
    return 1


def parse_manifest():
    if not MANIFEST.exists():
        return None, f"{MANIFEST.relative_to(ROOT)} is missing"
    try:
        manifest = json.loads(MANIFEST.read_text())
    except json.JSONDecodeError as error:
        return None, f"manifest.json is not valid JSON: {error}"
    if not isinstance(manifest, dict):
        return None, "manifest.json is not an object"
    if manifest.get("id") != CATALOG_DIR.name:
        return None, "manifest id must equal its folder name smb-share"
    if not isinstance(manifest.get("id"), str) or not re.fullmatch(r"[a-z0-9-]+", manifest["id"]):
        return None, "manifest id must hold only lowercase letters, digits and hyphens"
    if manifest.get("name") != "SMB share":
        return None, "manifest name must be \"SMB share\""
    if not isinstance(manifest.get("version"), str) or not manifest["version"]:
        return None, "manifest version must be a non-empty string"
    contract = manifest.get("contract")
    if isinstance(contract, bool) or not isinstance(contract, int) or contract != 1:
        return None, "manifest contract must be the integer 1"
    if manifest.get("adapter") != "lua":
        return None, "manifest adapter must be \"lua\""
    entry = manifest.get("entry")
    if not isinstance(entry, str) or not entry or "/" in entry or entry in (".", ".."):
        return None, "manifest entry must be a file name in the catalog folder"
    if not (CATALOG_DIR / entry).is_file():
        return None, f"manifest entry {entry} does not exist in the catalog folder"
    settings = manifest.get("settings")
    if not isinstance(settings, list):
        return None, "manifest settings must be a list"
    by_key = {}
    allowed_types = {"text", "url", "secret", "number", "bool"}
    for item in settings:
        if not isinstance(item, dict):
            return None, "a settings entry is not an object"
        key = item.get("key")
        if not isinstance(key, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", key):
            return None, f"settings key {key!r} is not valid"
        if key in ("type", "name"):
            return None, f"settings key {key!r} is not allowed"
        if key in by_key:
            return None, f"settings key {key!r} is repeated"
        if item.get("type") not in allowed_types:
            return None, f"settings key {key!r} has an unknown type"
        if "label" in item and not isinstance(item["label"], str):
            return None, f"settings key {key!r} has a non-string label"
        if "required" in item and not isinstance(item["required"], bool):
            return None, f"settings key {key!r} has a non-boolean required flag"
        by_key[key] = item
    expected = {
        "url": ("url", True),
        "user": ("text", False),
        "password": ("secret", False),
    }
    for key, (kind, required) in expected.items():
        item = by_key.get(key)
        if item is None:
            return None, f"manifest has no {key!r} setting"
        if item.get("type") != kind:
            return None, f"manifest setting {key!r} must have type {kind!r}"
        if bool(item.get("required", False)) != required:
            return None, f"manifest setting {key!r} required flag is wrong"
    return manifest, ""


def parse_lua():
    if not CATALOG_LUA.exists():
        return None, f"{CATALOG_LUA.relative_to(ROOT)} is missing"
    text = CATALOG_LUA.read_text()
    code = squash(text).replace("( ", "(").replace(" )", ")")
    if "smb.list(" not in code:
        return None, "catalog.lua does not call smb.list"
    if "smb.read(" not in code:
        return None, "catalog.lua does not call smb.read"
    if "to = out" not in code:
        return None, "catalog.lua does not pass to = out to smb.read"
    if "offset = offset" not in code:
        return None, "catalog.lua does not pass offset to smb.read"
    if "settings.user" not in code or "settings.password" not in code:
        return None, "catalog.lua does not pass settings.user and settings.password to smb"
    if "entry.dir" not in code:
        return None, "catalog.lua does not skip folders"
    for extension in ("%.nsp$", "%.xci$", "%.nup$"):
        if extension not in text:
            return None, f"catalog.lua does not accept the {extension} extension"
    if "log(" not in text:
        return None, "catalog.lua does not log its smb.list and smb.read results"
    if not re.search(r"\blist\s*=\s*list\b|\bfunction\s+list\b", text):
        return None, "catalog.lua has no list function"
    if not re.search(r"\bcover\s*=\s*cover\b|\bfunction\s+cover\b", text):
        return None, "catalog.lua has no cover function"
    if not re.search(r"\bfetch\s*=\s*fetch\b|\bfunction\s+fetch\b", text):
        return None, "catalog.lua has no fetch function"
    if not re.search(r"return\s*\{[^}]*list\s*=[^}]*fetch\s*=", code) and \
            not re.search(r"return\s*\{[^}]*list\s*=[^}]*cover\s*=[^}]*fetch\s*=", code):
        return None, "catalog.lua does not return a table with list, cover and fetch"
    return text, ""


def main():
    for path in (SCRIPT, SCRIPT_TEST):
        if not path.exists():
            return fail(f"{path.relative_to(ROOT)} is missing")
        try:
            ast.parse(path.read_text())
        except SyntaxError as error:
            return fail(f"{path.relative_to(ROOT)} is not valid Python: {error}")
    script_text = SCRIPT.read_text()
    if "smb://" not in script_text:
        return fail("start-samba-share.py does not print an smb:// address")
    if "dperson/samba" not in script_text:
        return fail("start-samba-share.py does not default to the dperson/samba image")

    manifest, reason = parse_manifest()
    if manifest is None:
        return fail(reason)
    lua_text, reason = parse_lua()
    if lua_text is None:
        return fail(reason)

    for path in (SWITCHES_H, SWITCHES_CPP, SMB_READ, ENV_FILE, README, DOC, WORKFLOW):
        if not path.exists():
            return fail(f"{path.relative_to(ROOT)} is missing")

    switches_h = SWITCHES_H.read_text()
    if "// EDEN_CATALOG_SMB_TRACE:" not in switches_h:
        return fail("switches.h does not document EDEN_CATALOG_SMB_TRACE")
    if "bool CatalogSmbTraceEnabled();" not in switches_h:
        return fail("switches.h does not declare CatalogSmbTraceEnabled")

    switches_cpp = SWITCHES_CPP.read_text()
    read_once = ('const bool kCatalogSmbTrace = '
                 'Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_SMB_TRACE"));')
    if read_once not in switches_cpp:
        return fail("switches.cpp does not read EDEN_CATALOG_SMB_TRACE once at start, default off")
    if "bool CatalogSmbTraceEnabled() { return kCatalogSmbTrace; }" not in switches_cpp:
        return fail("switches.cpp does not define CatalogSmbTraceEnabled")
    if "setenv(\"EDEN_CATALOG_SMB_TRACE\"" in switches_cpp:
        return fail("switches.cpp turns EDEN_CATALOG_SMB_TRACE on by itself")

    if '"EDEN_CATALOG_SMB_TRACE"' not in ENV_FILE.read_text():
        return fail("game_env_file.h does not list EDEN_CATALOG_SMB_TRACE as read once at start")

    smb_read = SMB_READ.read_text()
    if '#include "remote/switches.h"' not in smb_read:
        return fail("smb_read.cpp does not include remote/switches.h")
    if "CatalogSmbTraceEnabled()" not in smb_read:
        return fail("smb_read.cpp does not check CatalogSmbTraceEnabled before logging")
    trace_format = '"[remote] %s %s: %s\\n"'
    if trace_format not in smb_read:
        return fail("smb_read.cpp does not write the [remote] trace line format")
    for needle in ('Trace("smb.list"', 'Trace("smb.read"', '"offset="', '" bytes="'):
        if needle not in smb_read:
            return fail(f"smb_read.cpp does not trace {needle}")
    for line in smb_read.splitlines():
        if "password" in line and "smb2_set_password" not in line and "//" not in line.split("password")[0]:
            return fail("smb_read.cpp uses the password outside smb2_set_password")

    readme = README.read_text()
    if "EDEN_CATALOG_SMB_TRACE" not in readme:
        return fail("README.md does not mention EDEN_CATALOG_SMB_TRACE")
    if "docs/SMB-SHARE.md" not in readme:
        return fail("README.md does not link docs/SMB-SHARE.md")

    doc = DOC.read_text()
    for needle in ("tools/start-samba-share.py", "EDEN_CATALOG_SOURCES=1",
                   "EDEN_CATALOG_LUA_ADAPTER=1", "EDEN_CATALOG_SMB_READ=1",
                   "EDEN_CATALOG_SMB_TRACE=1", "catalog:smb-share",
                   "/data/eglantineps5/catalogs/smb-share", "sources.json", "smb.list",
                   "smb.read", "smb-test.nsp"):
        if needle not in doc:
            return fail(f"docs/SMB-SHARE.md does not mention {needle}")

    if 'Eden::ConfigFile("remote/sources.json")' not in SERVICES.read_text():
        return fail("eden_services.cpp does not set the sources.json path to config/remote")
    if "/data/eglantineps5/config/remote/sources.json" not in doc:
        return fail("docs/SMB-SHARE.md does not give the sources.json path "
                    "/data/eglantineps5/config/remote/sources.json")
    if "/data/eglantineps5/sources.json" in doc:
        return fail("docs/SMB-SHARE.md gives /data/eglantineps5/sources.json, "
                    "but the app reads config/remote/sources.json")

    if "[remote] smb.read smb://192.168.1.20/games/smb-test.nsp: offset=0 bytes=4096" not in doc:
        return fail("docs/SMB-SHARE.md does not give the smb.read success line as smb_read.cpp "
                    "writes it, with a colon after the address")

    workflow = WORKFLOW.read_text()
    for command in ("python3 -B tools/check-smb-share.py",
                    "python3 -B tools/test_start_samba_share.py"):
        if command not in workflow:
            return fail(f".github/workflows/release.yml does not run {command!r}")

    print("SMB share catalog PASS: the example catalog is valid contract v1, calls smb.list and "
          "smb.read, and EDEN_CATALOG_SMB_TRACE gates its read-once trace lines")
    return 0


if __name__ == "__main__":
    sys.exit(main())
