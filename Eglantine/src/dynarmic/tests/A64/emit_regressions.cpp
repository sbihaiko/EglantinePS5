// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Emitter regressions found by tools/jitbench/fuzz: each instruction compiled in a normal block
// (Run) must give the result single-stepping gives, without the emitter throwing.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <oaknut/oaknut.hpp>

#include "./testenv.h"
#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/optimization_flags.h"

using namespace Dynarmic;
using namespace oaknut::util;

// The LSE atomic halt fix (Lichii nx2 c0152980c9) ships off by default behind its own switch.
extern "C" int eden_lse_atomic_halt_retry_env;
extern "C" bool eden_lse_atomic_halt_retry();

namespace {

// Enables EDEN_DYNARMIC_LSE_ATOMIC_HALT_RETRY for one test and puts it back, so the rest of the
// suite still runs with the default.
class LseAtomicHaltRetryOn {
public:
    LseAtomicHaltRetryOn() : saved(eden_lse_atomic_halt_retry_env) {
        eden_lse_atomic_halt_retry_env = 1;
    }
    ~LseAtomicHaltRetryOn() {
        eden_lse_atomic_halt_retry_env = saved;
    }
    LseAtomicHaltRetryOn(const LseAtomicHaltRetryOn&) = delete;
    LseAtomicHaltRetryOn& operator=(const LseAtomicHaltRetryOn&) = delete;

private:
    int saved;
};

class HaltOnSvcEnv final : public A64TestEnv {
public:
    A64::Jit* jit = nullptr;
    bool svc = false;
    void CallSVC(std::uint32_t) override {
        svc = true;
        jit->HaltExecution();
    }
};

template<typename Gen>
Vector RunV0(bool step, Gen&& gen) {
    HaltOnSvcEnv env;
    oaknut::VectorCodeGenerator code{env.code_mem, nullptr};
    gen(code);
    code.SVC(0);
    A64::UserConfig config{};
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    A64::Jit jit{config};
    env.jit = &jit;
    jit.SetPC(0);
    jit.SetVector(0, {0x0123456789ABCDEF, 0xFEDCBA9876543210});
    jit.SetVector(1, {0x1122334455667788, 0x99AABBCCDDEEFF00});
    if (step) {
        while (!env.svc) jit.Step();
    } else {
        jit.Run();
    }
    return jit.GetVector(0);
}

}  // namespace

TEST_CASE("A64: SM4E table address", "[a64][emit_regressions]") {
    // The S-box was addressed as an absolute disp32 memory operand: Xbyak error 15 ("can't use
    // 64bit disp") whenever the host image sits above 4 GiB (PIE, Windows).
    const auto gen = [](auto& code) { code.SM4E(V0.S4(), V1.S4()); };
    REQUIRE(RunV0(false, gen) == RunV0(true, gen));
}

TEST_CASE("A64: LSE atomics retry an exclusive store that fails with a halt pending",
          "[a64][emit_regressions]") {
    // The ported fix is off by default; this test needs EDEN_DYNARMIC_LSE_ATOMIC_HALT_RETRY.
    const LseAtomicHaltRetryOn retry_on;
    REQUIRE(eden_lse_atomic_halt_retry());
    // Another core stores 9 over the 7 the atomic read, failing its exclusive store, and halts
    // the Jit (UserDefined2). The atomic is built from an exclusive read and an exclusive store,
    // so it must not retire with the stale 7: Run returns at the atomic with no register
    // changed, and the instruction runs again. X3 checks that the write before the atomic
    // reached the JIT state.
    struct CompetingStoreEnv final : A64TestEnv {
        A64::Jit* jit{};
        bool svc{};
        bool fail_next{};
        void CallSVC(std::uint32_t) override {
            svc = true;
            jit->HaltExecution();
        }
        bool Compete(u64 vaddr, size_t size) {
            MemoryWrite(vaddr, 9, size);
            jit->HaltExecution(HaltReason::UserDefined2);
            fail_next = false;
            return false;
        }
        bool MemoryWriteExclusive32(u64 vaddr, std::uint32_t value, std::uint32_t expected) override {
            return fail_next ? Compete(vaddr, 4)
                             : A64TestEnv::MemoryWriteExclusive32(vaddr, value, expected);
        }
        bool MemoryWriteExclusive64(u64 vaddr, std::uint64_t value, std::uint64_t expected) override {
            return fail_next ? Compete(vaddr, 8)
                             : A64TestEnv::MemoryWriteExclusive64(vaddr, value, expected);
        }
    };
    struct Atomic {
        const char* name;
        u32 encoding;  // Rs = 1, Rt = 2, Rn = 0
        u64 x1, x2;
        size_t result_reg;
        u64 result, memory;
    };
    const auto atomic = GENERATE(
        Atomic{"LDADD W1, W2, [X0]", 0xb8210002, 42, 0x55, 2, 9, 51},
        Atomic{"SWP W1, W2, [X0]", 0xb8218002, 42, 0x55, 2, 9, 42},
        Atomic{"CAS W1, W2, [X0]", 0x88a17c02, 7, 42, 1, 9, 9},
        Atomic{"LDADD X1, X2, [X0]", 0xf8210002, 42, 0x55, 2, 9, 51},
        Atomic{"SWP X1, X2, [X0]", 0xf8218002, 42, 0x55, 2, 9, 42},
        Atomic{"CAS X1, X2, [X0]", 0xc8a17c02, 7, 42, 1, 9, 9});
    // The fastmem variant's address is outside its 4 KiB window, so the atomic takes the stub.
    const bool fastmem = GENERATE(false, true);
    const bool check_halt = GENERATE(false, true);
    const bool host_frames = GENERATE(false, true);
    CAPTURE(atomic.name, fastmem, check_halt, host_frames);
    const size_t size = (atomic.encoding >> 30) == 3 ? 8 : 4;

    CompetingStoreEnv env;
    env.code_mem = {
        0x94000002,  // BL +8
        0xd4000001,  // SVC #0
        0x91000463,  // ADD X3, X3, #1
        atomic.encoding,
        0xd28000a3,  // MOV X3, #5
        0xd65f03c0,  // RET
    };
    ExclusiveMonitor monitor{1};
    A64::UserConfig config{};
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.fastmem_exclusive_access = false;
    config.check_halt_on_memory_access = check_halt;
    config.processor_id = 0;
    config.global_monitor = &monitor;
    std::vector<u8> fastmem_window(4096);
    if (fastmem) {
        config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(fastmem_window.data());
        config.fastmem_address_space_bits = 12;
        config.silently_mirror_fastmem = false;
        config.fastmem_exclusive_access = true;
        config.unsafe_optimizations = true;
        config.optimizations |= OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
    }
    config.omit_block_frame = config.host_call_return = config.compact_block_exits = host_frames;
    A64::Jit jit{config};
    env.jit = &jit;

    constexpr u64 address = 0x1000;
    env.MemoryWrite(address, 7, size);
    jit.SetPC(0);
    jit.SetRegister(0, address);
    jit.SetRegister(1, atomic.x1);
    jit.SetRegister(2, atomic.x2);
    jit.SetRegister(3, 100);
    env.fail_next = true;

    CHECK(Has(jit.Run(), HaltReason::UserDefined2));
    CHECK(!env.svc);
    CHECK(jit.GetPC() == 12);
    CHECK(jit.GetRegister(1) == atomic.x1);
    CHECK(jit.GetRegister(2) == atomic.x2);
    CHECK(jit.GetRegister(3) == 101);
    CHECK(jit.GetRegister(30) == 4);
    CHECK(env.MemoryRead(address, size) == 9);

    for (int runs = 0; !env.svc && runs < 4; ++runs) {
        jit.Run();
    }
    REQUIRE(env.svc);
    CHECK(jit.GetRegister(atomic.result_reg) == atomic.result);
    CHECK(jit.GetRegister(3) == 5);
    CHECK(env.MemoryRead(address, size) == atomic.memory);
}

TEST_CASE("A64: a memory abort at an LSE atomic keeps the register written before it",
          "[a64][emit_regressions]") {
    // The ported fix is off by default; this test needs EDEN_DYNARMIC_LSE_ATOMIC_HALT_RETRY.
    const LseAtomicHaltRetryOn retry_on;
    REQUIRE(eden_lse_atomic_halt_retry());
    // The block leaves at the atomic's own PC with no register changed. X2's write before the
    // atomic must reach the JIT state for that exit, so GetSetElimination cannot fold it into
    // the atomic's own write of X2.
    struct AbortOnAtomicReadEnv final : A64TestEnv {
        A64::Jit* jit{};
        bool abort_next = true;
        void CallSVC(std::uint32_t) override {
            jit->HaltExecution();
        }
        u64 MemoryRead(u64 vaddr, size_t size) override {
            if (abort_next && vaddr == 0x1000 && size == 4) {
                abort_next = false;
                jit->HaltExecution(HaltReason::MemoryAbort);
            }
            return A64TestEnv::MemoryRead(vaddr, size);
        }
    };

    AbortOnAtomicReadEnv env;
    env.code_mem = {
        0x94000002,  // BL +8
        0xd4000001,  // SVC #0
        0x91000463,  // ADD X3, X3, #1
        0xd2800aa2,  // MOV X2, #0x55
        0xb8210002,  // LDADD W1, W2, [X0]
        0xd28000a3,  // MOV X3, #5
        0xd65f03c0,  // RET
    };
    ExclusiveMonitor monitor{1};
    A64::UserConfig config{};
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.check_halt_on_memory_access = true;
    config.global_monitor = &monitor;
    A64::Jit jit{config};
    env.jit = &jit;

    constexpr u64 address = 0x1000;
    env.MemoryWrite(address, 7, 4);
    jit.SetPC(0);
    jit.SetRegister(0, address);
    jit.SetRegister(1, 42);
    jit.SetRegister(2, 0);
    jit.SetRegister(3, 100);

    CHECK(Has(jit.Run(), HaltReason::MemoryAbort));
    CHECK(jit.GetPC() == 16);
    CHECK(jit.GetRegister(2) == 0x55);
    CHECK(jit.GetRegister(3) == 101);
    CHECK(env.MemoryRead(address, 4) == 7);
}
