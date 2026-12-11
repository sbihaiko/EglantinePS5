// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// ptxas emits ATOM and RED with INC or DEC on a 32-bit word for atom.global.inc.u32,
// atom.global.dec.u32 and their red forms (sm_52 and sm_53). They must update memory: a plain
// load leaves every counter they serve unchanged.

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate/impl/impl.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"

namespace {

namespace IR = Shader::IR;

constexpr u64 Sched = 0x001F8000FC0007E0ULL;
constexpr u64 Exit = 0xE30000000007000FULL;
// LDC.64 R2, c[0x0][0x110]: a storage buffer address.
constexpr u64 LoadStorageAddress = 0xEF90000000000000ULL | (5ULL << 48) | (0x110ULL << 20) |
                                   (0xFFULL << 8) | 2;
// ptxas -arch=sm_53: ATOM.E.INC R0, [R2], R0 and ATOM.E.DEC R0, [R2], R0, size U32.
constexpr u64 AtomInc = 0xED31000000070200ULL;
constexpr u64 AtomDec = 0xED41000000070200ULL;
// RED.E.INC [R2], R0 and RED.E.DEC [R2+0x4], R0, size U32.
constexpr u64 RedInc = 0xEBF9000001870200ULL;
constexpr u64 RedDec = 0xEBF9000042070200ULL;
// ATOM.E.INC with size S32: PTX has no signed increment, so this stays a load.
constexpr u64 AtomIncSigned = AtomInc | (1ULL << 49);

class StubEnvironment : public Shader::Environment {
public:
    StubEnvironment() {
        stage = Shader::Stage::Compute;
    }

    u64 ReadInstruction(u32) override {
        return 0;
    }
    u32 ReadCbufValue(u32, u32) override {
        return 0;
    }
    Shader::TextureType ReadTextureType(u32) override {
        return Shader::TextureType::Color2D;
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return {};
    }
    bool IsTexturePixelFormatInteger(u32) override {
        return false;
    }
    u32 ReadViewportTransformState() override {
        return 0;
    }
    u32 TextureBoundBuffer() const override {
        return 0;
    }
    u32 LocalMemorySize() const override {
        return 0;
    }
    u32 SharedMemorySize() const override {
        return 0;
    }
    std::array<u32, 3> WorkgroupSize() const override {
        return {32, 1, 1};
    }
    bool HasHLEMacroState() const override {
        return false;
    }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}
};

class HandWrittenEnvironment final : public StubEnvironment {
public:
    explicit HandWrittenEnvironment(const std::vector<u64>& instructions) {
        start_address = 0;
        // A scheduling word wherever the decoder expects one.
        u32 address = 0;
        std::size_t next = 0;
        while (next < instructions.size()) {
            code.push_back(address % 32 == 0 ? Sched : instructions[next++]);
            address += sizeof(u64);
        }
    }

    u64 ReadInstruction(u32 address) override {
        const std::size_t index = address / sizeof(u64);
        return index < code.size() ? code[index] : 0;
    }

private:
    std::vector<u64> code;
};

/// The opcodes one instruction puts in its block.
struct BlockOpcodes {
    std::vector<IR::Opcode> opcodes;

    [[nodiscard]] bool Contains(IR::Opcode opcode) const {
        return std::ranges::find(opcodes, opcode) != opcodes.end();
    }
};

BlockOpcodes TranslateInstruction(u64 instruction, bool red) {
    Shader::ObjectPool<IR::Inst> pool{256};
    IR::Block block{pool};
    StubEnvironment env;
    Shader::Maxwell::TranslatorVisitor visitor{env, block};
    if (red) {
        visitor.RED(instruction);
    } else {
        visitor.ATOM(instruction);
    }
    BlockOpcodes result;
    for (const IR::Inst& inst : block.Instructions()) {
        result.opcodes.push_back(inst.GetOpcode());
    }
    return result;
}

/// A translated program, and whether the storage pass kept an increment or a decrement.
struct TranslatedProgram {
    bool storage_inc{};
    bool storage_dec{};
    std::vector<u32> words;
};

TranslatedProgram TranslateAndEmit(u64 instruction) {
    HandWrittenEnvironment env{{LoadStorageAddress, instruction, Exit}};
    Shader::ObjectPool<IR::Inst> inst_pool{8192};
    Shader::ObjectPool<IR::Block> block_pool{32};
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_pool{32};
    Shader::HostTranslateInfo host{};
    Shader::Maxwell::Flow::CFG cfg{env, flow_pool, 0};
    IR::Program program{
        Shader::Maxwell::TranslateProgram(inst_pool, block_pool, env, cfg, host)};
    TranslatedProgram result;
    for (IR::Block* const block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            result.storage_inc |= inst.GetOpcode() == IR::Opcode::StorageAtomicInc32;
            result.storage_dec |= inst.GetOpcode() == IR::Opcode::StorageAtomicDec32;
        }
    }
    Shader::Profile profile{};
    profile.supported_spirv = 0x00010300;
    Shader::Backend::Bindings bindings;
    result.words = Shader::Backend::SPIRV::EmitSPIRV(profile, {}, program, bindings);
    return result;
}

/// SPIR-V instructions with `opcode`, counted as their words are laid out.
std::size_t CountOpcode(const std::vector<u32>& words, u32 opcode) {
    std::size_t count = 0;
    for (std::size_t at = 5; at < words.size();) {
        const u32 length = words[at] >> 16;
        if (length == 0) {
            break;
        }
        if ((words[at] & 0xFFFF) == opcode) {
            ++count;
        }
        at += length;
    }
    return count;
}

} // Anonymous namespace

TEST_CASE("Maxwell ATOM and RED increment and decrement 32-bit words",
          "[shader][maxwell][atomic]") {
    SECTION("ATOM.E.INC") {
        CHECK(TranslateInstruction(AtomInc, false).Contains(IR::Opcode::GlobalAtomicInc32));
    }
    SECTION("ATOM.E.DEC") {
        CHECK(TranslateInstruction(AtomDec, false).Contains(IR::Opcode::GlobalAtomicDec32));
    }
    SECTION("RED.E.INC") {
        CHECK(TranslateInstruction(RedInc, true).Contains(IR::Opcode::GlobalAtomicInc32));
    }
    SECTION("RED.E.DEC") {
        CHECK(TranslateInstruction(RedDec, true).Contains(IR::Opcode::GlobalAtomicDec32));
    }
    SECTION("ATOM.E.INC with a signed size stays a load") {
        const BlockOpcodes signed_inc = TranslateInstruction(AtomIncSigned, false);
        CHECK_FALSE(signed_inc.Contains(IR::Opcode::GlobalAtomicInc32));
        CHECK(signed_inc.Contains(IR::Opcode::LoadGlobal32));
    }
}

TEST_CASE("A 32-bit increment or decrement reaches the storage buffer as a compare-exchange loop",
          "[shader][maxwell][atomic][spirv]") {
    // OpAtomicCompareExchange, the loop that every increment and decrement is built from.
    constexpr u32 OpAtomicCompareExchange = 230;
    const auto check = [](u64 instruction, bool inc) {
        const TranslatedProgram program = TranslateAndEmit(instruction);
        CHECK(program.storage_inc == inc);
        CHECK(program.storage_dec == !inc);
        CHECK(CountOpcode(program.words, OpAtomicCompareExchange) == 1);
    };
    SECTION("ATOM.E.INC") {
        check(AtomInc, true);
    }
    SECTION("ATOM.E.DEC") {
        check(AtomDec, false);
    }
    SECTION("RED.E.INC") {
        check(RedInc, true);
    }
    SECTION("RED.E.DEC") {
        check(RedDec, false);
    }
}
