// Host check for the Ampere uniform-register FSEL (0xc08) and the closing self-branch that ends a
// loop whose exits are predicated. Returns 0 when both lower, 1 otherwise.
#include <array>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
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

int failures = 0;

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

void Expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}
} // namespace

int main() {
    {
        const Instruction predicated_exit{{0x094d, 0, 0x03800000, 0}};
        const Instruction loop_back{{0x7947, 0xffffffd0, 0x0383ffff, 0}};
        const std::array code{Nop, predicated_exit, loop_back, SelfBranch, Nop, InvalidBranch};
        const auto captured = Capture(code);
        Expect(captured == std::pair{Result::Complete, 3u},
               "capture ends at the closing self-branch after a predicated-EXIT loop");
        const auto lowered = LowerToMaxwell(code);
        if (!lowered) std::printf("  lowering error: %s\n", std::string(lowered.error).c_str());
        Expect(static_cast<bool>(lowered), "lowering ends at the same self-branch");
        if (lowered) {
            Expect(lowered.source_size == 4 * sizeof(Instruction),
                   "lowered source_size covers four instructions");
        }
    }
    {
        const Instruction fsel_ur{{0x20207c08, 0x00000005, 0x08800000, 0x000fca00}};
        const auto lowered = LowerToMaxwell(std::array{fsel_ur, Exit});
        if (!lowered) std::printf("  lowering error: %s\n", std::string(lowered.error).c_str());
        Expect(static_cast<bool>(lowered), "uniform-register FSEL (0xc08) lowers cleanly");
    }
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
