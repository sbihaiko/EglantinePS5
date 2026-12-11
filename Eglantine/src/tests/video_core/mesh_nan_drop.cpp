// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Compute mesh emulation (RuntimeInfo::mesh_as_compute) checks each primitive corner for NaN when
// the drop is on (EDEN_NX2_MESH_NAN_DROP=1). The prologue stores NaN for every position word, so a
// corner the program never wrote fails the same check.

#include <algorithm>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spirv/unified1/spirv.hpp11>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/runtime_info.h"

namespace {
using namespace Shader;
namespace SPIRV = Shader::Backend::SPIRV;

struct Instruction {
    spv::Op op;
    std::span<const u32> operands;
};

std::vector<Instruction> Instructions(const std::vector<u32>& code) {
    std::vector<Instruction> result;
    for (size_t offset = 5; offset < code.size();) {
        const u32 count{code[offset] >> 16};
        REQUIRE(count != 0);
        REQUIRE(offset + count <= code.size());
        result.push_back({static_cast<spv::Op>(code[offset] & 0xffff),
                          std::span<const u32>(code).subspan(offset + 1, count - 1)});
        offset += count;
    }
    return result;
}

MeshInfo TriangleMesh() {
    MeshInfo mesh;
    mesh.payload_words = 32;
    mesh.max_vertices = 3;
    mesh.max_primitives = 1;
    mesh.topology = 4;
    for (const IR::Attribute attribute : {IR::Attribute::PositionX, IR::Attribute::PositionY,
                                          IR::Attribute::PositionZ, IR::Attribute::PositionW}) {
        mesh.vertex_lines.push_back(static_cast<u32>(attribute));
    }
    return mesh;
}

std::vector<u32> EmitComputeMesh(bool drop_nan) {
    ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::IREmitter ir{block};
    ir.Prologue();
    ir.Epilogue();

    IR::Program program;
    program.stage = Stage::Mesh;
    program.workgroup_size = {32, 1, 1};
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    program.syntax_list = {{{.block = &block}, IR::AbstractSyntaxNode::Type::Block},
                           {{}, IR::AbstractSyntaxNode::Type::Return}};
    program.mesh = TriangleMesh();
    program.info.is_mesh = true;
    program.info.uses_workgroup_id = true;
    program.info.uses_local_invocation_id = true;

    RuntimeInfo runtime_info;
    runtime_info.mesh_as_compute = true;
    runtime_info.mesh_drop_nan = drop_nan;
    runtime_info.mesh_output_binding = 4;
    Profile profile;
    profile.supported_spirv = 0x00010500;
    Backend::Bindings bindings;
    return SPIRV::EmitSPIRV(profile, runtime_info, program, bindings);
}
} // Anonymous namespace

TEST_CASE("Compute mesh emulation checks each primitive corner for NaN only when the drop is on",
          "[video_core][spirv][mesh_emulation][nan_drop]") {
    const MeshInfo mesh{TriangleMesh()};
    const u32 corners{mesh.PrimitiveVertices()};
    const auto position_lines{static_cast<u32>(mesh.vertex_lines.size())};
    const auto nan_tests = [](const std::vector<u32>& code) {
        const auto instructions{Instructions(code)};
        return std::ranges::count_if(instructions, [](const Instruction& inst) {
            return inst.op == spv::Op::OpIsNan;
        });
    };

    REQUIRE(nan_tests(EmitComputeMesh(false)) == 0);
    REQUIRE(nan_tests(EmitComputeMesh(true)) == mesh.max_primitives * corners * position_lines);
}
