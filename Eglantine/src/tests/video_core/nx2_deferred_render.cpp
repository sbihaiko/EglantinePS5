// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #38: the deferred GPURender path keeps its switches off by default, the stream ring
// epochs tell a recycled region from a live one, and the handle program walkers report the cbuf
// words and storage bindings a handle program reads.

#include <cstdlib>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/shader_info.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/renderer_vulkan/vk_stream_ring.h"

namespace {

class ScopedEnv {
public:
    explicit ScopedEnv(const char* name) : name_{name}, saved_{Saved(name)} {}
    ~ScopedEnv() {
        Restore(name_, saved_);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

    void Set(const char* value) {
        if (value != nullptr) {
            setenv(name_, value, 1);
        } else {
            unsetenv(name_);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }

    static std::optional<std::string> Saved(const char* name) {
        const char* const value = std::getenv(name);
        return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
    }
    static void Restore(const char* name, const std::optional<std::string>& value) {
        if (value) {
            setenv(name, value->c_str(), 1);
        } else {
            unsetenv(name);
        }
    }

private:
    const char* name_;
    std::optional<std::string> saved_;
};

} // namespace

TEST_CASE("Deferred render switches default off and read the environment",
          "[video_core][nx2][deferred_render]") {
    ScopedEnv deferred{"EDEN_NX2_PORT_DEFERRED_RENDER"};
    ScopedEnv split_fast{"EDEN_NX2_PORT_GPUSPLIT_FAST"};
    ScopedEnv front_fast{"EDEN_NX2_PORT_FRONT_FAST"};
    ScopedEnv query_span{"EDEN_NX2_PORT_QUERY_SPAN"};

    deferred.Set(nullptr);
    split_fast.Set(nullptr);
    front_fast.Set(nullptr);
    query_span.Set(nullptr);
    CHECK_FALSE(VideoCore::PortSwitches::DeferredRender());
    CHECK_FALSE(VideoCore::PortSwitches::GpuSplitFast());
    CHECK_FALSE(VideoCore::PortSwitches::FrontFast());
    CHECK_FALSE(VideoCore::PortSwitches::QuerySpan());

    deferred.Set("1");
    split_fast.Set("1");
    front_fast.Set("1");
    query_span.Set("1");
    CHECK(VideoCore::PortSwitches::DeferredRender());
    CHECK(VideoCore::PortSwitches::GpuSplitFast());
    CHECK(VideoCore::PortSwitches::FrontFast());
    CHECK(VideoCore::PortSwitches::QuerySpan());
}

TEST_CASE("Stream ring epochs detect a recycled region", "[video_core][stream_ring][epochs]") {
    constexpr size_t Regions = 8;
    constexpr size_t RegionBytes = 4096;
    constexpr size_t RingBytes = Regions * RegionBytes;
    Vulkan::StreamRing<Regions> ring{RingBytes, 256};
    const auto always_free = [](u64) { return true; };
    std::vector<size_t> offsets;
    for (size_t i = 0; i < Regions - 1; ++i) {
        const std::optional<size_t> offset = ring.Allocate(RegionBytes, 1, always_free);
        REQUIRE(offset.has_value());
        CHECK(*offset == i * RegionBytes);
        offsets.push_back(*offset);
        if (i == 0) {
            const auto [epoch0, epoch1] = ring.RegionEpochs(offsets[0], RegionBytes);
            REQUIRE(epoch0 == 1);
            CHECK(epoch0 == epoch1);
        }
        if (i == Regions / 2 - 1) {
            // Four regions behind the cursor: the last reusable lag.
            const auto [epoch0, epoch1] = ring.RegionEpochs(offsets[0], RegionBytes);
            CHECK(epoch0 == 1);
            CHECK(ring.IsRangeReusable(offsets[0], RegionBytes, epoch0, epoch1));
        }
    }
    // The eighth allocation wraps the cursor back to region 0 in a new epoch.
    const std::optional<size_t> wrapped = ring.Allocate(RegionBytes, 2, always_free);
    REQUIRE(wrapped.has_value());
    CHECK(*wrapped == 0);
    const auto [old_epoch0, old_epoch1] = ring.RegionEpochs(0, RegionBytes);
    CHECK(old_epoch0 == 2);
    CHECK(old_epoch1 == 2);
    CHECK_FALSE(ring.IsRangeReusable(0, RegionBytes, 1, 1));
    CHECK_FALSE(ring.IsRangeReusable(0, RegionBytes, 0, 0));

    const std::optional<size_t> after_wrap = ring.Allocate(RegionBytes, 3, always_free);
    REQUIRE(after_wrap.has_value());
    CHECK(*after_wrap == RegionBytes);
    const auto [live0, live1] = ring.RegionEpochs(*after_wrap, RegionBytes);
    CHECK(live0 == 2);
    CHECK(ring.IsRangeReusable(*after_wrap, RegionBytes, live0, live1));
    CHECK_FALSE(ring.IsRangeReusable(*after_wrap, 0, live0, live1));
    ring.TouchRange(*after_wrap, RegionBytes, 7);
    const auto [touched0, touched1] = ring.RegionEpochs(*after_wrap, RegionBytes);
    CHECK(touched0 == live0);
    CHECK(touched1 == live1);
}

TEST_CASE("Handle program walkers report cbuf spans and storage bindings",
          "[video_core][shader][handle_program]") {
    using Shader::HandleOp;
    const std::vector<u32> code{
        static_cast<u32>(HandleOp::Immediate), 4,
        static_cast<u32>(HandleOp::Cbuf), 2, 16,
        static_cast<u32>(HandleOp::Storage), 3,
        static_cast<u32>(HandleOp::CbufDynamic), 1,
        static_cast<u32>(HandleOp::Tee), 0,
        static_cast<u32>(HandleOp::Load), 0,
    };
    std::vector<std::tuple<u32, u32, u32>> cbufs;
    Shader::ForEachHandleProgramCbuf(code, [&](u32 index, u32 begin, u32 end) {
        cbufs.emplace_back(index, begin, end);
    });
    REQUIRE(cbufs.size() == 2);
    CHECK(std::get<0>(cbufs[0]) == 2);
    CHECK(std::get<1>(cbufs[0]) == 16);
    CHECK(std::get<2>(cbufs[0]) == 20);
    CHECK(std::get<0>(cbufs[1]) == 1);
    CHECK(std::get<1>(cbufs[1]) == 0);
    CHECK(std::get<2>(cbufs[1]) == ~u32{0});

    std::vector<u32> storages;
    Shader::ForEachHandleProgramStorage(code, [&](u32 binding) { storages.push_back(binding); });
    REQUIRE(storages.size() == 1);
    CHECK(storages[0] == 3);
}
