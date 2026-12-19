// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_front_macro_dispatch.h"
#include "video_core/nx2_port_switches.h"

namespace {

std::mutex SwitchEnvMutex;

/// Saves the switch environment variable and its read value. The destructor restores both, even
/// after a failed requirement, because a switch read changes process-wide atomics.
class ScopedSwitchEnv {
public:
    explicit ScopedSwitchEnv(const char* name_) : name{name_} {
        if (const char* const previous = std::getenv(name); previous != nullptr) {
            saved = previous;
        }
    }
    ~ScopedSwitchEnv() {
        if (saved) {
            setenv(name, saved->c_str(), 1);
        } else {
            unsetenv(name);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedSwitchEnv(const ScopedSwitchEnv&) = delete;
    ScopedSwitchEnv& operator=(const ScopedSwitchEnv&) = delete;

private:
    const char* name;
    std::optional<std::string> saved;
};

using VideoCommon::Nx2FrontMacroDispatchIncreasing;
using VideoCommon::Nx2FrontMacroDispatchInline;
using VideoCommon::Nx2FrontMacroDispatchNonIncreasing;
using VideoCommon::Nx2FrontMacroDispatchOnce;
using VideoCommon::Nx2FrontMacroFastTrack;
using VideoCommon::Nx2FrontMacroJitFastTrack;
using VideoCommon::Nx2FrontMacroKeepsInstanceCoalesce;
using VideoCommon::Nx2FrontMacroRun;

constexpr u32 NonPullerMethods = 0x40;
constexpr u32 MacroRegistersStart = 0xE00;

Nx2FrontMacroRun Run(u32 method, u32 count, std::size_t index, std::size_t size) {
    Nx2FrontMacroRun run{};
    run.method = method;
    run.count = count;
    run.index = index;
    run.size = size;
    run.semaphore_watch = 0;
    run.split_front_macros = true;
    run.maxwell3d = true;
    run.native_turing = true;
    run.mme_capture = false;
    run.pending_acquire = false;
    return run;
}
} // Anonymous namespace

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): the direct front macro dispatch of Lichii cc549b0d15
// (PR 3246). The DMA pusher hands a whole command batch to the 3D front macro engine without a
// per-word DmaPusher::CallMethod loop. The switch is off by default and read from the environment
// at start.
TEST_CASE("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH is off by default and read at start",
          "[video_core][nx2_port_front_macro_dispatch]") {
    std::lock_guard lock{SwitchEnvMutex};
    ScopedSwitchEnv restore{"EDEN_NX2_PORT_FRONT_MACRO_DISPATCH"};
    using VideoCore::PortSwitches::FrontMacroDispatch;
    unsetenv("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(FrontMacroDispatch());
    setenv("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(FrontMacroDispatch());
    setenv("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(FrontMacroDispatch());
    unsetenv("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(FrontMacroDispatch());
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): the shared guard requires an enabled split front, a
// full batch inside the command list, no pending acquire, no semaphore watch, no MME capture, the
// 3D subchannel and a native Turing macro engine.
TEST_CASE("The direct front macro guard rejects blocked or incomplete batches",
          "[video_core][nx2_port_front_macro_dispatch]") {
    const auto ok = Run(0x100, 4, 10, 20);
    CHECK(Nx2FrontMacroDispatchIncreasing(ok, NonPullerMethods, MacroRegistersStart));
    // Batch does not fit in the command list.
    CHECK_FALSE(
        Nx2FrontMacroDispatchIncreasing(Run(0x100, 4, 16, 20), NonPullerMethods, MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchIncreasing(Run(0x100, 4, 15, 20), NonPullerMethods,
                                          MacroRegistersStart));
    // A zero-count batch never dispatches.
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(Run(0x100, 0, 10, 20), NonPullerMethods,
                                                MacroRegistersStart));
    // An overflowing method range or command index never passes the guard.
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(Run(0xFFFFFFF0u, 0x20, 0, 100),
                                                NonPullerMethods, MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(Run(0xDFF, 0xFFFFFFFFu, 0, 100),
                                                NonPullerMethods, MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(
        Run(0x100, 4, std::numeric_limits<std::size_t>::max(), 20), NonPullerMethods,
        MacroRegistersStart));
    // A pending acquire, a semaphore watch, an active capture, a disabled split, another
    // subchannel or a foreign macro engine each block the dispatch.
    auto pending = ok;
    pending.pending_acquire = true;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(pending, NonPullerMethods, MacroRegistersStart));
    auto semaphore = ok;
    semaphore.semaphore_watch = 1;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(semaphore, NonPullerMethods, MacroRegistersStart));
    auto capture = ok;
    capture.mme_capture = true;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(capture, NonPullerMethods, MacroRegistersStart));
    auto no_split = ok;
    no_split.split_front_macros = false;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(no_split, NonPullerMethods, MacroRegistersStart));
    auto compute = ok;
    compute.maxwell3d = false;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(compute, NonPullerMethods, MacroRegistersStart));
    auto interpreter = ok;
    interpreter.native_turing = false;
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(interpreter, NonPullerMethods,
                                                MacroRegistersStart));
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): increasing, non-increasing, inline and increase-once
// headers each accept their own method range and count shape.
TEST_CASE("Increasing and non-increasing batches stay below the macro register range",
          "[video_core][nx2_port_front_macro_dispatch]") {
    // Increasing: method >= non-puller and method + count <= MacroRegistersStart.
    CHECK_FALSE(
        Nx2FrontMacroDispatchIncreasing(Run(0x3F, 4, 0, 20), NonPullerMethods, MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchIncreasing(Run(0x40, 4, 0, 20), NonPullerMethods,
                                          MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchIncreasing(Run(0xDFE, 2, 0, 20), NonPullerMethods,
                                          MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchIncreasing(Run(0xDFF, 2, 0, 20), NonPullerMethods,
                                                MacroRegistersStart));
    // Non-increasing: same method floor, and the method stays below the macro register range so
    // the batch never crosses into it.
    CHECK_FALSE(Nx2FrontMacroDispatchNonIncreasing(Run(0x3F, 4, 0, 20), NonPullerMethods,
                                                   MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchNonIncreasing(Run(0x40, 4, 0, 20), NonPullerMethods,
                                             MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchNonIncreasing(Run(0xDFF, 2, 0, 20), NonPullerMethods,
                                             MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchNonIncreasing(Run(0xE00, 2, 0, 20), NonPullerMethods,
                                                   MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchNonIncreasing(Run(0x100, 0, 0, 20), NonPullerMethods,
                                                   MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchNonIncreasing(Run(0x100, 4, 17, 20), NonPullerMethods,
                                                   MacroRegistersStart));
    auto pending = Run(0x100, 4, 0, 20);
    pending.pending_acquire = true;
    CHECK_FALSE(Nx2FrontMacroDispatchNonIncreasing(pending, NonPullerMethods, MacroRegistersStart));
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): inline headers carry only the method, with no
// argument batch, and increase-once headers start at the macro register range with a full batch.
TEST_CASE("Inline and increase-once headers use their own dispatch shape",
          "[video_core][nx2_port_front_macro_dispatch]") {
    // Inline: no argument count, method >= non-puller, whole slots fit with count 0.
    CHECK(Nx2FrontMacroDispatchInline(Run(0x100, 0, 2, 10), NonPullerMethods));
    CHECK_FALSE(Nx2FrontMacroDispatchInline(Run(0x100, 1, 2, 10), NonPullerMethods));
    CHECK_FALSE(Nx2FrontMacroDispatchInline(Run(0x3F, 0, 2, 10), NonPullerMethods));
    CHECK(Nx2FrontMacroDispatchInline(Run(0x100, 0, 2, 3), NonPullerMethods));
    CHECK_FALSE(Nx2FrontMacroDispatchInline(Run(0x100, 0, 2, 2), NonPullerMethods));
    auto semaphore = Run(0x100, 0, 2, 10);
    semaphore.semaphore_watch = 1;
    CHECK_FALSE(Nx2FrontMacroDispatchInline(semaphore, NonPullerMethods));
    auto pending_inline = Run(0x100, 0, 2, 10);
    pending_inline.pending_acquire = true;
    CHECK_FALSE(Nx2FrontMacroDispatchInline(pending_inline, NonPullerMethods));
    // IncreaseOnce: method >= MacroRegistersStart and a non-empty batch.
    CHECK(Nx2FrontMacroDispatchOnce(Run(0xE00, 4, 2, 10), MacroRegistersStart));
    CHECK(Nx2FrontMacroDispatchOnce(Run(0xE10, 1, 2, 10), MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchOnce(Run(0xDFF, 4, 2, 10), MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchOnce(Run(0xE00, 0, 2, 10), MacroRegistersStart));
    CHECK_FALSE(Nx2FrontMacroDispatchOnce(Run(0xE00, 4, 7, 10), MacroRegistersStart));
    auto no_engine = Run(0xE00, 4, 2, 10);
    no_engine.native_turing = false;
    CHECK_FALSE(Nx2FrontMacroDispatchOnce(no_engine, MacroRegistersStart));
    auto pending_once = Run(0xE00, 4, 2, 10);
    pending_once.pending_acquire = true;
    CHECK_FALSE(Nx2FrontMacroDispatchOnce(pending_once, MacroRegistersStart));
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): the fast macro track requires state blocks, same-value
// skipping, no verification, a tracking shadow RAM control, no profiler, no capture, the perf GPU
// path, no pending instance coalesce and no pending draw.
TEST_CASE("The fast macro track needs the full fast emit preconditions",
          "[video_core][nx2_port_front_macro_dispatch]") {
    CHECK(Nx2FrontMacroFastTrack(true, true, false, true, false, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(false, true, false, true, false, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, false, false, true, false, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, true, true, false, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, false, false, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, true, true, false, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, true, false, true, true, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, true, false, false, false, 0, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, true, false, false, true, 1, false));
    CHECK_FALSE(Nx2FrontMacroFastTrack(true, true, false, true, false, false, true, 0, true));
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): the x64 macro JIT fast emit requires an untraced,
// non-predicate run on the perf GPU path with the same fast emit conditions.
TEST_CASE("The x64 macro JIT fast emit needs an untraced non-predicate run",
          "[video_core][nx2_port_front_macro_dispatch]") {
    CHECK(Nx2FrontMacroJitFastTrack(false, false, true, true, true, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(true, false, true, true, true, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, true, true, true, true, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, false, true, true, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, false, true, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, true, false, false, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, true, true, true, true, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, true, true, false, false, false, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, true, true, false, true, true, false));
    CHECK_FALSE(Nx2FrontMacroJitFastTrack(false, false, true, true, true, false, true, false, true));
}

// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH (#38): a state write keeps the coalesced instance decision
// only for the draw end and the vertex and index buffer first/count methods.
TEST_CASE("Only the instance coalesce methods keep the ready instance decision",
          "[video_core][nx2_port_front_macro_dispatch]") {
    constexpr std::array<u32, 5> Keep{0x544, 0x680, 0x681, 0x682, 0x683};
    CHECK(Nx2FrontMacroKeepsInstanceCoalesce(0x544, Keep));
    CHECK(Nx2FrontMacroKeepsInstanceCoalesce(0x680, Keep));
    CHECK(Nx2FrontMacroKeepsInstanceCoalesce(0x681, Keep));
    CHECK(Nx2FrontMacroKeepsInstanceCoalesce(0x682, Keep));
    CHECK(Nx2FrontMacroKeepsInstanceCoalesce(0x683, Keep));
    CHECK_FALSE(Nx2FrontMacroKeepsInstanceCoalesce(0x543, Keep));
    CHECK_FALSE(Nx2FrontMacroKeepsInstanceCoalesce(0x684, Keep));
    CHECK_FALSE(Nx2FrontMacroKeepsInstanceCoalesce(0x100, Keep));
}
