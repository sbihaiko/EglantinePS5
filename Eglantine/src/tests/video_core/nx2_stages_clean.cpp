// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_stages_clean.h"
#include "video_core/nx2_staging_shared.h"

// EDEN_NX2_PORT_STAGES_CLEAN and EDEN_NX2_PORT_STAGING_UNSHARED (#38): the StagesClean
// pipeline cache early return, the ShaderCache stage check and the staging buffer pool unshared
// flag of Lichii cc549b0d15 (PR 3246). Both switches are off by default and read from the
// environment at start.
TEST_CASE("The PR 3246 stages-clean switches are off by default and read at start",
          "[video_core][nx2_port_stages_clean]") {
    struct SwitchCase {
        const char* name;
        bool (*read)() noexcept;
    };
    const SwitchCase switches[] = {
        {"EDEN_NX2_PORT_STAGES_CLEAN", &VideoCore::PortSwitches::StagesClean},
        {"EDEN_NX2_PORT_STAGING_UNSHARED", &VideoCore::PortSwitches::StagingUnshared},
    };
    for (const SwitchCase& sw : switches) {
        INFO(sw.name);
        unsetenv(sw.name);
        VideoCore::PortSwitches::ReadSwitch();
        CHECK_FALSE(sw.read());
        setenv(sw.name, "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
        CHECK(sw.read());
        setenv(sw.name, "0", 1);
        VideoCore::PortSwitches::ReadSwitch();
        CHECK_FALSE(sw.read());
        unsetenv(sw.name);
        VideoCore::PortSwitches::ReadSwitch();
        CHECK_FALSE(sw.read());
    }
}

// EDEN_NX2_PORT_STAGES_CLEAN (#38): StagesClean is true only when no shader register changed,
// the last stage lookup was valid, no deletion bumped the removal serial, and the bound memory
// manager is the one that lookup saw.
TEST_CASE("Shader stages are clean only with no dirty flag, a valid lookup, same serial and memory",
          "[video_core][nx2_port_stages_clean]") {
    using VideoCommon::Nx2StagesClean;
    using VideoCommon::Nx2StagesCleanState;
    const u8 memory_a{};
    const u8 memory_b{};
    const Nx2StagesCleanState clean{
        .shader_dirty = false,
        .last_shaders_valid = true,
        .removal_serial = 7,
        .seen_removal_serial = 7,
        .gpu_memory = &memory_a,
        .seen_gpu_memory = &memory_a,
    };
    CHECK(Nx2StagesClean(clean));

    Nx2StagesCleanState dirty = clean;
    dirty.shader_dirty = true;
    CHECK_FALSE(Nx2StagesClean(dirty));

    Nx2StagesCleanState invalid = clean;
    invalid.last_shaders_valid = false;
    CHECK_FALSE(Nx2StagesClean(invalid));

    Nx2StagesCleanState removed = clean;
    removed.removal_serial = 8;
    CHECK_FALSE(Nx2StagesClean(removed));

    Nx2StagesCleanState remapped = clean;
    remapped.seen_gpu_memory = &memory_b;
    CHECK_FALSE(Nx2StagesClean(remapped));
}

// EDEN_NX2_PORT_STAGES_CLEAN (#38): the graphics lookup keeps the current pipeline without
// refreshing the key only when the key is unchanged, a pipeline is current, no vertex input is
// lent, the stages are clean, and the draw is not a native mesh draw. The call site gates the
// helper on PortSwitches::StagesClean() with a short-circuit &&, so with the switch off the
// helper and its state reads do not run at all and the base path runs.
TEST_CASE("Graphics lookup keeps the current pipeline only with clean stages and an unchanged key",
          "[video_core][nx2_port_stages_clean]") {
    using VideoCommon::Nx2KeepCurrentGraphicsPipeline;
    CHECK(Nx2KeepCurrentGraphicsPipeline(true, true, false, true, false));
    CHECK_FALSE(Nx2KeepCurrentGraphicsPipeline(false, true, false, true, false));
    CHECK_FALSE(Nx2KeepCurrentGraphicsPipeline(true, false, false, true, false));
    CHECK_FALSE(Nx2KeepCurrentGraphicsPipeline(true, true, true, true, false));
    CHECK_FALSE(Nx2KeepCurrentGraphicsPipeline(true, true, false, false, false));
    CHECK_FALSE(Nx2KeepCurrentGraphicsPipeline(true, true, false, true, true));
}

// EDEN_NX2_PORT_STAGING_UNSHARED (#38): a pool shares its stream buffer only with no arena
// clock, render recorders on, and not unshared while the switch is on. Off, the unshared flag
// changes nothing and the base rule answers.
TEST_CASE("Staging pool shares its stream unless it is unshared under the switch",
          "[video_core][nx2_port_stages_clean]") {
    using VideoCommon::Nx2StagingPoolShared;
    // Base rule: no arena clock and render recorders on.
    CHECK(Nx2StagingPoolShared(false, false, false, true));
    CHECK_FALSE(Nx2StagingPoolShared(false, false, true, true));
    CHECK_FALSE(Nx2StagingPoolShared(false, false, false, false));
    // Off, the unshared flag is ignored.
    CHECK(Nx2StagingPoolShared(false, true, false, true));
    // On, an unshared pool keeps its stream buffer to itself.
    CHECK(Nx2StagingPoolShared(true, false, false, true));
    CHECK_FALSE(Nx2StagingPoolShared(true, true, false, true));
    CHECK_FALSE(Nx2StagingPoolShared(true, true, true, true));
    CHECK_FALSE(Nx2StagingPoolShared(true, true, false, false));
}
