#!/usr/bin/env python3
# EglantinePS5 - Host check of the source-editing rules (remote/source_edit.h).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""check-source-edit.py

Builds headless/source_edit_check.cpp with the host's C++ compiler and runs it: the fields a
source type shows, the checks before Save, and how a secret stays hidden. Needs no network, no
server and no third-party library, so it runs on any host with a C++20 compiler.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADLESS = ROOT / "headless"


def main():
    compiler = os.environ.get("HOST_CXX", "c++")
    with tempfile.TemporaryDirectory(prefix="source-edit-check-") as work:
        binary = Path(work) / "source_edit_check"
        flags = ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{HEADLESS}"]
        subprocess.run([compiler, *flags, str(HEADLESS / "source_edit_check.cpp"),
                        str(HEADLESS / "remote/source_edit.cpp"), "-o", str(binary)], check=True)
        return subprocess.run([str(binary)], timeout=60).returncode


if __name__ == "__main__":
    sys.exit(main())
