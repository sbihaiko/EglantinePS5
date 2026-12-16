#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test of the Switch 2 task/mesh compute fallback default (issue #178).

Every Switch 2 title (program ids 0400...) takes the compute fallback for task and mesh draws
unless EDEN_NX2_FORCE_MESH_FALLBACK names another value. An explicit 0 keeps native task/mesh
draws, and a title that is not a Switch 2 title keeps native task/mesh draws. The pure decision
in headless/mesh_fallback.h is compiled and run here. The source check pins the launch in
headless/main.cpp, the switch in vulkan_device.cpp, the once-per-launch cleanup, the launch log
line and the job that runs this check.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / "headless" / "mesh_fallback.h"
MAIN = ROOT / "headless" / "main.cpp"
VULKAN = ROOT / "Eglantine" / "src" / "video_core" / "vulkan_common" / "vulkan_device.cpp"
ENV = ROOT / "headless" / "game_env_file.h"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"


def squash(text):
    return re.sub(r"\s+", " ", text)


if not HEADER.exists():
    print(f"RED: {HEADER.relative_to(ROOT)} is missing")
    sys.exit(1)

TEST = r'''
#include "mesh_fallback.h"

#include <cstdint>
#include <cstdio>
#include <initializer_list>

using Eden::MeshFallback::Decide;
using Eden::MeshFallback::IsSwitch2Title;
using Eden::MeshFallback::Requested;

static int Fail(const char* what, std::uint64_t title_id) {
    std::fprintf(stderr, "FAIL: %s (title 0x%016llx)\n", what,
                 static_cast<unsigned long long>(title_id));
    return 1;
}

int main() {
    constexpr std::uint64_t kHyruleWarriors = 0x04003F40232DE000ULL;
    constexpr std::uint64_t kMarioKartWorld = 0x0400C3F00006E000ULL;
    constexpr std::uint64_t kOcarinaOfTime = 0x0400486024DEC000ULL;
    constexpr std::uint64_t kSwitch2Low = 0x0400000000000000ULL;
    constexpr std::uint64_t kSwitch1Title = 0x0100606026F12000ULL;
    constexpr std::uint64_t kBelowSwitch2 = 0x03FFFFFFFFFFFFFFULL;
    constexpr std::uint64_t kAboveSwitch2 = 0x0500000000000000ULL;

    // The switch spelling: set, non-empty and not "0".
    if (Requested(nullptr) || Requested("") || Requested("0")) {
        std::puts("FAIL: an unset, empty or zero value asked for the fallback");
        return 1;
    }
    if (!Requested("1") || !Requested("true") || !Requested("yes") || !Requested("on")) {
        std::puts("FAIL: a truthy value did not ask for the fallback");
        return 2;
    }

    for (const std::uint64_t title : {kHyruleWarriors, kMarioKartWorld, kOcarinaOfTime, kSwitch2Low}) {
        if (!IsSwitch2Title(title)) return Fail("AC1: a Switch 2 title is not one", title);
        // AC1: no switch names EDEN_NX2_FORCE_MESH_FALLBACK: the launch turns the fallback on.
        const auto unset = Decide(title, nullptr);
        if (!unset.fallback || !unset.title_default)
            return Fail("AC1: an unset switch did not default a Switch 2 title to the fallback", title);
        // AC2: EDEN_NX2_FORCE_MESH_FALLBACK=0 keeps native task/mesh draws.
        const auto off = Decide(title, "0");
        if (off.fallback || off.title_default)
            return Fail("AC2: an explicit 0 did not keep native task/mesh draws", title);
        // An explicit value wins over the title default.
        const auto on = Decide(title, "1");
        if (!on.fallback || on.title_default)
            return Fail("AC2: an explicit 1 did not ask for the fallback", title);
        const auto truthy = Decide(title, "true");
        if (!truthy.fallback || truthy.title_default)
            return Fail("AC2: an explicit truthy value did not ask for the fallback", title);
        const auto empty = Decide(title, "");
        if (empty.fallback || empty.title_default)
            return Fail("AC2: an explicit empty value did not keep native task/mesh draws", title);
    }

    for (const std::uint64_t title : {kSwitch1Title, std::uint64_t{0}, kBelowSwitch2, kAboveSwitch2}) {
        if (IsSwitch2Title(title)) return Fail("AC3: a non-Switch 2 title is a Switch 2 title", title);
        // AC3: a title that is not a Switch 2 title keeps native task/mesh draws.
        const auto unset = Decide(title, nullptr);
        if (unset.fallback || unset.title_default)
            return Fail("AC3: an unset switch did not keep native task/mesh draws", title);
        // An explicit 1 still asks for the fallback for any title.
        const auto on = Decide(title, "1");
        if (!on.fallback || on.title_default)
            return Fail("AC3: an explicit 1 did not ask for the fallback", title);
    }
    std::puts("switch2 mesh fallback decision PASS");
    return 0;
}
'''

compiler = next((c for c in (os.environ.get("CXX"), "clang++-18", "clang++", "g++") if c and shutil.which(c)), None)
if compiler is None:
    sys.exit("no C++ compiler found (CXX, clang++-18, clang++ or g++)")
with tempfile.TemporaryDirectory(prefix="eden-switch2-mesh-fallback-") as work:
    work = pathlib.Path(work)
    (work / "check.cpp").write_text(TEST)
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "headless"), str(work / "check.cpp"), "-o", str(work / "check")],
        capture_output=True, text=True, timeout=120)
    if built.returncode != 0:
        sys.stderr.write(built.stderr)
        sys.exit("switch 2 mesh fallback check failed to compile")
    result = subprocess.run([str(work / "check")], capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "switch2 mesh fallback decision PASS" not in result.stdout:
        sys.stderr.write(result.stdout + result.stderr)
        sys.exit(f"switch 2 mesh fallback check failed: exit {result.returncode}")

main = MAIN.read_text()
main_code = squash(main)
vulkan = VULKAN.read_text()
vulkan_code = squash(vulkan)

# The launch uses the one shared decision, and the old Ocarina-only default is gone.
if '#include "mesh_fallback.h"' not in main:
    sys.exit("headless/main.cpp does not include mesh_fallback.h")
if "Eden::MeshFallback::Decide(" not in main_code:
    sys.exit("headless/main.cpp does not use the shared mesh fallback decision")
if "std::getenv(Eden::MeshFallback::kSwitch)" not in main_code:
    sys.exit("headless/main.cpp does not read EDEN_NX2_FORCE_MESH_FALLBACK through kSwitch")
if 'setenv(Eden::MeshFallback::kSwitch, "1", 1);' not in main_code:
    sys.exit("headless/main.cpp does not turn the title default on")
if "mesh_fallback_ours = true;" not in main_code:
    sys.exit("headless/main.cpp does not record that it set the switch")
if "SCOPE_EXIT { if (mesh_fallback_ours) unsetenv(Eden::MeshFallback::kSwitch); };" not in main_code:
    sys.exit("headless/main.cpp does not clear its default at the end of the launch")
if "0x0400486024DEC000ULL && !forced" in main_code or "native_asked" in main_code:
    sys.exit("headless/main.cpp still has the Ocarina-only fallback default")
if "static bool fallback_ours" in main_code:
    sys.exit("headless/main.cpp still carries the fallback default across launches")
if 'getenv("EDEN_NX2_FORCE_MESH_FALLBACK")' in main_code:
    sys.exit("headless/main.cpp still reads EDEN_NX2_FORCE_MESH_FALLBACK by name")

# AC4: the launch log names the fallback for the title, keeping Ocarina of Time's line.
if 'Eden::Report("launch", "Ocarina of Time: task/mesh draws take the compute fallback");' not in main_code:
    sys.exit("headless/main.cpp no longer logs the Ocarina of Time fallback line")
if ('std::string("Switch 2 title ") + Eden::GameEnv::TitleKey(mesh_title) + '
        '": task/mesh draws take the compute fallback"' not in main_code):
    sys.exit("headless/main.cpp does not log the fallback with the Switch 2 title")

# The Vulkan device reads the switch with the shared spelling: explicit 0 or empty keeps native.
if '#include "headless/mesh_fallback.h"' not in vulkan:
    sys.exit("vulkan_device.cpp does not include headless/mesh_fallback.h")
if "Eden::MeshFallback::Requested(" not in vulkan_code:
    sys.exit("vulkan_device.cpp does not use MeshFallback::Requested for the switch")
if 'std::getenv("EDEN_NX2_FORCE_MESH_FALLBACK") != nullptr' in vulkan_code:
    sys.exit("vulkan_device.cpp still treats any set value as on")
if "EDEN_NX2_FORCE_MESH_FALLBACK: VK_EXT_mesh_shader disabled" not in vulkan_code:
    sys.exit("the existing VK_EXT_mesh_shader disabled log line changed")

# A game's own file can set the switch, so it must not be read once at app start.
if "EDEN_NX2_FORCE_MESH_FALLBACK" in ENV.read_text():
    sys.exit("headless/game_env_file.h lists EDEN_NX2_FORCE_MESH_FALLBACK as read once at start")

# The CI workflow runs this host check.
if "python3 -B tools/check-switch2-mesh-fallback.py" not in WORKFLOW.read_text():
    sys.exit(".github/workflows/release.yml does not run check-switch2-mesh-fallback.py")

print("Switch 2 mesh fallback PASS: every Switch 2 title defaults to the compute fallback, "
      "explicit 0 keeps native, and other titles keep native")
