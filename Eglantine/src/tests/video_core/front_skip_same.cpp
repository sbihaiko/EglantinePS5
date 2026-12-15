// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #137: with EDEN_NX2_FRONT_SKIP_SAME=1, the split front drops a plain state register write
// whose value the register already holds and passes repeated writes to side-effect registers.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/settings.h"
#include "core/core.h"
#include "tests/core/system_test_context.h"
#include "video_core/engines/engine_interface.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/front_skip_same.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2.h"
#include "video_core/nx2_port_switches.h"

namespace {

using Tegra::Engines::Maxwell3D;

constexpr const char* FrontSkipEnv = "EDEN_NX2_FRONT_SKIP_SAME";
constexpr u32 PlainRegister = MAXWELL3D_REG_INDEX(rasterize_enable);
constexpr u32 DrawMethod = MAXWELL3D_REG_INDEX(draw.begin);
constexpr u32 SemaphoreMethod = MAXWELL3D_REG_INDEX(report_semaphore.query);
constexpr u32 MacroMethod = 0xE00;

class RecordingEngine final : public Tegra::Engines::EngineInterface {
public:
    RecordingEngine() {
        reports_fast_draw_breaks = true;
        execution_mask.reset();
        execution_mask.set(DrawMethod);
        execution_mask.set(SemaphoreMethod);
        execution_mask.set(MacroMethod);
    }

    void CallMethod(Core::System&, u32 method, u32 argument, bool) override {
        std::scoped_lock lock{mutex};
        writes.emplace_back(method, argument);
    }

    void CallMultiMethod(Core::System&, u32 method, const u32* base_start, u32 amount,
                         u32) override {
        std::scoped_lock lock{mutex};
        for (u32 i = 0; i < amount; ++i) {
            writes.emplace_back(method, base_start[i]);
        }
    }

    [[nodiscard]] std::vector<std::pair<u32, u32>> Writes() const {
        std::scoped_lock lock{mutex};
        return writes;
    }

    [[nodiscard]] u32 Count(u32 method) const {
        std::scoped_lock lock{mutex};
        return static_cast<u32>(
            std::count_if(writes.begin(), writes.end(),
                          [method](const auto& write) { return write.first == method; }));
    }

private:
    mutable std::mutex mutex;
    std::vector<std::pair<u32, u32>> writes;
};

class SplitFixture {
public:
    explicit SplitFixture(bool switch_on) : split{VideoCommon::GpuSplit::Get()} {
        system.Initialize();
        ampere = Tegra::g_nx2_ampere.exchange(true);
        const char* const previous_env = std::getenv(FrontSkipEnv);
        previous = previous_env != nullptr ? std::optional<std::string>{previous_env} : std::nullopt;
        if (switch_on) {
            setenv(FrontSkipEnv, "1", 1);
        } else {
            unsetenv(FrontSkipEnv);
        }
        VideoCore::PortSwitches::ReadSwitch();
        backend = Settings::values.renderer_backend.GetValue();
        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
        split.ConfigureRenderFollower(true, true, true);
        split.MaybeStart(system);
    }

    ~SplitFixture() {
        split.Stop();
        split.ConfigureRenderFollower(false, false, false);
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere.store(ampere);
        if (previous) {
            setenv(FrontSkipEnv, previous->c_str(), 1);
        } else {
            unsetenv(FrontSkipEnv);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }

    SplitFixture(const SplitFixture&) = delete;
    SplitFixture& operator=(const SplitFixture&) = delete;

    ScopedSystemTestContext context;
    Core::System system;
    VideoCommon::GpuSplit& split;
    bool ampere{};
    std::optional<std::string> previous;
    Settings::RendererBackend backend{};
};

} // namespace

TEST_CASE("With the front same-value switch off every register write reaches the back",
          "[video_core][front_skip_same]") {
    SplitFixture fixture{false};
    REQUIRE_FALSE(VideoCore::PortSwitches::FrontSkipSame());
    REQUIRE(fixture.split.Active());
    RecordingEngine engine;
    fixture.split.Method(&engine, PlainRegister, 0x42, true, nullptr);
    fixture.split.Method(&engine, PlainRegister, 0x42, true, nullptr);
    // An executable method consumes the method sink that holds the plain writes.
    fixture.split.Method(&engine, DrawMethod, 1, true, nullptr);
    fixture.split.Drain(VideoCommon::DrainSite::Other);
    REQUIRE(engine.Count(PlainRegister) == 2);
}

TEST_CASE("With the front same-value switch on a repeated plain state write does not reach the back",
          "[video_core][front_skip_same]") {
    SplitFixture fixture{true};
    REQUIRE(VideoCore::PortSwitches::FrontSkipSame());
    REQUIRE(fixture.split.Active());
    RecordingEngine engine;
    fixture.split.Method(&engine, PlainRegister, 0x42, true, nullptr);
    fixture.split.Method(&engine, PlainRegister, 0x42, true, nullptr);
    fixture.split.Method(&engine, PlainRegister, 0x43, true, nullptr);
    fixture.split.Method(&engine, PlainRegister, 0x43, true, nullptr);
    // An executable method consumes the method sink that holds the plain writes.
    fixture.split.Method(&engine, DrawMethod, 1, true, nullptr);
    fixture.split.Drain(VideoCommon::DrainSite::Other);
    REQUIRE(engine.Count(PlainRegister) == 2);
    const auto writes = engine.Writes();
    const auto plain = [&writes] {
        std::vector<u32> values;
        for (const auto& [method, value] : writes) {
            if (method == PlainRegister) {
                values.push_back(value);
            }
        }
        return values;
    }();
    REQUIRE(plain == std::vector<u32>{0x42, 0x43});
}

TEST_CASE("With the front same-value switch on repeated side-effect writes still reach the back",
          "[video_core][front_skip_same]") {
    SplitFixture fixture{true};
    REQUIRE(fixture.split.Active());
    RecordingEngine engine;
    for (const u32 method : {DrawMethod, SemaphoreMethod, MacroMethod}) {
        fixture.split.Method(&engine, method, 1, true, nullptr);
        fixture.split.Method(&engine, method, 1, true, nullptr);
    }
    fixture.split.Drain(VideoCommon::DrainSite::Other);
    REQUIRE(engine.Count(DrawMethod) == 2);
    REQUIRE(engine.Count(SemaphoreMethod) == 2);
    REQUIRE(engine.Count(MacroMethod) == 2);
}

TEST_CASE("The front same-value window counts dropped writes one window at a time",
          "[video_core][front_skip_same]") {
    VideoCommon::FrontSkipSameWindow window;
    using Clock = VideoCommon::FrontSkipSameWindow::Clock;
    const Clock::time_point start{};
    window.Note(start);
    window.Note(start + std::chrono::seconds{1});
    REQUIRE(window.Pending().dropped == 2);
    window.Note(start + std::chrono::seconds{6});
    REQUIRE(window.Pending().dropped == 1);
}
