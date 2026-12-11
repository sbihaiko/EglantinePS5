// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <span>
#include <utility>
#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/program_capture.h"

namespace {
using Shader::Ampere::Instruction;
using Shader::Ampere::LowerToMaxwell;
using Shader::Ampere::ProgramCaptureState;
using Result = ProgramCaptureState::Result;

constexpr Instruction Exit{{0x794d, 0, 0x03800000, 0}};
constexpr Instruction Nop{{0x7918, 0, 0, 0}};
constexpr Instruction SelfBranch{{0x7947, 0xfffffff0, 0x0383ffff, 0}};
constexpr Instruction InvalidBranch{{0x7947, 0x18, 0x03800000, 0}};

std::pair<Result, u32> Capture(std::span<const Instruction> code) {
    ProgramCaptureState capture;
    for (u32 index = 0; index < code.size(); ++index) {
        const Result result = capture.Observe(code[index], index);
        if (result != Result::Continue) {
            return {result, index};
        }
    }
    return {Result::Continue, static_cast<u32>(code.size())};
}
} // namespace

TEST_CASE("Ampere closing self-branch ends a loop whose exits are predicated",
          "[video_core][ampere][capture]") {
    const Instruction predicated_exit{{0x094d, 0, 0x03800000, 0}};
    const Instruction loop_back{{0x7947, 0xffffffd0, 0x0383ffff, 0}};
    const std::array code{Nop, predicated_exit, loop_back, SelfBranch, Nop, InvalidBranch};
    CHECK(Capture(code) == std::pair{Result::Complete, 3u});
    const auto lowered = LowerToMaxwell(code);
    INFO(lowered.error);
    REQUIRE(static_cast<bool>(lowered));
    CHECK(lowered.source_size == 4 * sizeof(Instruction));
}

TEST_CASE("Ampere uniform-register FSEL (0xc08) lowers cleanly",
          "[video_core][ampere]") {
    const Instruction fsel_ur{{0x20207c08, 0x00000005, 0x08800000, 0x000fca00}};
    const auto lowered = LowerToMaxwell(std::array{fsel_ur, Exit});
    INFO(lowered.error);
    REQUIRE(static_cast<bool>(lowered));
}
