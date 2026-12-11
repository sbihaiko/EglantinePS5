// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"

namespace {
using Shader::Ampere::Instruction;
using Shader::Ampere::LoweringOptions;
using Shader::Ampere::LowerToMaxwell;
using Shader::Ampere::TessellationStage;

constexpr Instruction Exit{{0x0000794d, 0, 0x03800000, 0}};
// Word 2 bit 13 is the .PHYS flag, bits 24-31 of word 0 are the index register.
constexpr Instruction Ast{{0xff007322, 0x00007000, 0x00000cff, 0x001fe800}};
constexpr Instruction IndexedAst{{0x01007322, 0x00007000, 0x00000cff, 0x001fe800}};
constexpr Instruction PhysicalAld{{0xff007321, 0x00007001, 0x00002c00, 0x000e2800}};
constexpr Instruction PhysicalAst{{0xff007322, 0x00007000, 0x00002cff, 0x001fe800}};

constexpr std::string_view TessellationRefusal{"tessellation attribute access"};
constexpr std::string_view GeneralRefusal{"native indexed/patch attribute access"};
constexpr std::string_view IndexRefusal{"native attribute address or indexing"};

LoweringOptions Options(TessellationStage stage, bool refusal) {
    LoweringOptions options;
    options.tessellation_stage = stage;
    options.tessellation_attribute_refusal = refusal;
    return options;
}
} // namespace

TEST_CASE("Tessellation attribute refusal follows the switch default", "[video_core][ampere]") {
    // EDEN_NX2_TESS_ATTRIBUTE_REFUSAL is read once and defaults off.
    REQUIRE(LoweringOptions{}.tessellation_attribute_refusal ==
            Shader::Ampere::TessellationAttributeRefusalEnabled());
}

TEST_CASE("Switch off keeps the general tessellation refusal", "[video_core][ampere]") {
    for (const auto stage : {TessellationStage::Control, TessellationStage::Evaluation}) {
        const auto lowered =
            LowerToMaxwell(std::array{PhysicalAld, Exit}, Options(stage, false));
        REQUIRE_FALSE(lowered);
        REQUIRE(lowered.error == GeneralRefusal);
    }
}

TEST_CASE("Switch refuses physical attribute access in tessellation stages",
          "[video_core][ampere]") {
    for (const auto stage : {TessellationStage::Control, TessellationStage::Evaluation}) {
        for (const auto access : {PhysicalAld, PhysicalAst}) {
            const auto lowered = LowerToMaxwell(std::array{access, Exit}, Options(stage, true));
            REQUIRE_FALSE(lowered);
            REQUIRE(lowered.error == TessellationRefusal);
        }
    }
}

TEST_CASE("Tessellation stages refuse indexed attribute stores by default",
          "[video_core][ampere]") {
    for (const auto stage : {TessellationStage::Control, TessellationStage::Evaluation}) {
        const auto lowered =
            LowerToMaxwell(std::array{IndexedAst, Exit}, Options(stage, false));
        REQUIRE_FALSE(lowered);
        REQUIRE(lowered.error == IndexRefusal);
    }
}

TEST_CASE("Switch refuses indexed attribute stores in tessellation control",
          "[video_core][ampere]") {
    const auto control = LowerToMaxwell(std::array{IndexedAst, Exit},
                                        Options(TessellationStage::Control, true));
    REQUIRE_FALSE(control);
    REQUIRE(control.error == TessellationRefusal);
    // b441f4a6bd covers stores in control only; evaluation keeps the general refusal.
    const auto evaluation = LowerToMaxwell(std::array{IndexedAst, Exit},
                                           Options(TessellationStage::Evaluation, true));
    REQUIRE_FALSE(evaluation);
    REQUIRE(evaluation.error == IndexRefusal);
}

TEST_CASE("Switch keeps the plain attribute store in tessellation control",
          "[video_core][ampere]") {
    REQUIRE(LowerToMaxwell(std::array{Ast, Exit}, Options(TessellationStage::Control, true)));
}

TEST_CASE("Switch leaves physical access outside tessellation to the general refusal",
          "[video_core][ampere]") {
    const auto lowered = LowerToMaxwell(std::array{PhysicalAld, Exit},
                                        Options(TessellationStage::None, true));
    REQUIRE_FALSE(lowered);
    REQUIRE(lowered.error == GeneralRefusal);
}
