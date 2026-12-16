#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the GPU drop write-back gate (#120, #132 item 3, #150).

EDEN_NX2_TC_GPU_DROP_WRITEBACK queues a collector write-back for a BadOverlap image on a title
whose write-backs are off (Ocarina of Time, To the Moon). Before the fix it skipped the overlap
download cap (1 MiB) and the newer-data check, because covered stayed false when the title's
writeback default was off. The gate is a pure header, so this test compiles it on the host and
checks its truth table, then checks that texture_cache.h uses it in the drop path.
"""
import os
import pathlib
import shutil
import subprocess
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / "Eglantine" / "src" / "video_core" / "texture_cache"
HEADER = HEADER_DIR / "collector_writeback.h"
TEXTURE_CACHE = HEADER_DIR / "texture_cache.h"

PROGRAM = r'''
#include "collector_writeback.h"

#include <cstdio>

using Eden::CollectorWriteback::ChecksNewerData;
using Eden::CollectorWriteback::GpuDropWritebackEligible;
using Eden::CollectorWriteback::QueuesGpuDropWriteback;

int main() {
    int failed = 0;
    auto check = [&failed](bool value, int line) {
        if (!value) {
            std::printf("failed at line %d\n", line);
            ++failed;
        }
    };
#define CHECK(value) check((value), __LINE__)
    // The drop write-back needs the switch, the overlap cap and a downloadable guest range.
    CHECK(GpuDropWritebackEligible(true, true, true));
    CHECK(!GpuDropWritebackEligible(false, true, true));
    CHECK(!GpuDropWritebackEligible(true, false, true));
    CHECK(!GpuDropWritebackEligible(true, true, false));
    // Both the overlap write-back and the drop write-back check newer data first.
    CHECK(ChecksNewerData(true, false));
    CHECK(ChecksNewerData(false, true));
    CHECK(ChecksNewerData(true, true));
    CHECK(!ChecksNewerData(false, false));
    // A drop candidate covered by newer data is not written back.
    CHECK(QueuesGpuDropWriteback(true, false));
    CHECK(!QueuesGpuDropWriteback(true, true));
    CHECK(!QueuesGpuDropWriteback(false, false));
    CHECK(!QueuesGpuDropWriteback(false, true));
#undef CHECK
    if (failed != 0) {
        std::printf("failed %d\n", failed);
        return 1;
    }
    std::puts("drop writeback gate ok");
    return 0;
}
'''


def _compiler():
    for name in (os.environ.get("CXX"), "clang++-18", "clang++", "g++"):
        if name and shutil.which(name):
            return name
    pytest.skip("no C++ compiler (CXX, clang++-18, clang++ or g++)")


@pytest.fixture(scope="module")
def check():
    compiler = _compiler()
    with tempfile.TemporaryDirectory(prefix="eden-drop-writeback-") as work:
        work = pathlib.Path(work)
        (work / "check.cpp").write_text(PROGRAM)
        binary = work / "check"
        built = subprocess.run(
            [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
             "-I", str(HEADER_DIR), str(work / "check.cpp"), "-o", str(binary)],
            capture_output=True, text=True, timeout=120)
        assert built.returncode == 0, built.stderr
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


def test_the_drop_write_back_applies_the_cap_and_newer_data_check(check):
    assert check.returncode == 0, check.stdout + check.stderr
    assert "drop writeback gate ok" in check.stdout, check.stdout + check.stderr


def test_the_gate_header_is_pure():
    assert HEADER.exists(), "collector_writeback.h is missing"
    text = HEADER.read_text()
    includes = {line.split("<", 1)[1].rstrip(">\n") for line in text.splitlines()
                if line.startswith("#include")}
    assert includes <= {"cstddef", "cstdint"}, includes
    for word in ("getenv", "pwrite", "pread", "Vulkan", "TextureCacheRuntime"):
        assert word not in text, f"the gate names {word}"


def test_the_collector_uses_the_gate_in_the_gpu_drop_path():
    text = TEXTURE_CACHE.read_text()
    assert '#include "video_core/texture_cache/collector_writeback.h"' in text, \
        "texture_cache.h does not include collector_writeback.h"
    start = text.index("const auto Cleanup =")
    end = text.index("const auto Collect =", start)
    cleanup = text[start:end]
    assert "within_overlap_cap" in cleanup and "OverlapDownloadMaxBytes()" in cleanup, \
        "the GPU drop write-back does not apply the overlap download cap"
    assert "CollectorWriteback::GpuDropWritebackEligible(" in cleanup, \
        "the GPU drop write-back does not use the shared gate"
    assert "CollectorWriteback::ChecksNewerData(overlap_writeback, drop_candidate)" in cleanup, \
        "the GPU drop write-back does not check newer data"
    assert "CollectorWriteback::QueuesGpuDropWriteback(drop_candidate, covered)" in cleanup, \
        "write_back_drop does not use the shared gate"
    assert "WritebackSwitches::GpuDropWriteback() && !covered" not in cleanup, \
        "the old uncapped, unchecked GPU drop write-back expression is still there"
    enabled_start = text.index("bool TextureCache<P>::OverlapWritebacksEnabled()")
    enabled_end = text.index("\n}\n", enabled_start)
    assert "GpuDropWriteback()" in text[enabled_start:enabled_end], \
        "the GPU drop write-back does not record its landed bytes and lost drops"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-q"]))
