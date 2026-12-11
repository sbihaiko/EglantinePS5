// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"

namespace {
using Shader::Ampere::Instruction;
using Shader::Ampere::LowerToMaxwell;
using Shader::Ampere::TessellationStage;

constexpr Instruction Exit{{0x0000794d, 0, 0x03800000, 0}};
// Word 2 bit 13 is the .PHYS flag, bits 24-31 of word 0 are the index register.
constexpr Instruction Ast{{0xff007322, 0x00007000, 0x00000cff, 0x001fe800}};
constexpr Instruction IndexedAst{{0x01007322, 0x00007000, 0x00000cff, 0x001fe800}};
constexpr Instruction PhysicalAld{{0xff007321, 0x00007001, 0x00002c00, 0x000e2800}};
constexpr Instruction PhysicalAst{{0xff007322, 0x00007000, 0x00002cff, 0x001fe800}};
} // namespace

TEST_CASE("Tessellation stages refuse physical attribute access", "[video_core][ampere]") {
    for (const auto stage : {TessellationStage::Control, TessellationStage::Evaluation}) {
        REQUIRE_FALSE(LowerToMaxwell(std::array{PhysicalAld, Exit}, false, false, {}, stage));
        REQUIRE_FALSE(LowerToMaxwell(std::array{PhysicalAst, Exit}, false, false, {}, stage));
    }
}

TEST_CASE("Tessellation stages refuse indexed attribute stores", "[video_core][ampere]") {
    for (const auto stage : {TessellationStage::Control, TessellationStage::Evaluation}) {
        REQUIRE_FALSE(LowerToMaxwell(std::array{IndexedAst, Exit}, false, false, {}, stage));
    }
}

TEST_CASE("Tessellation control keeps the plain attribute store", "[video_core][ampere]") {
    REQUIRE(LowerToMaxwell(std::array{Ast, Exit}, false, false, {}, TessellationStage::Control));
}
