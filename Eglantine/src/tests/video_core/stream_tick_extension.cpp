// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_stream_ring.h"

namespace {
struct TickPoolStub {
    u64 tick = 1;
    std::vector<u64> extended;

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return tick;
    }
    void ExtendTick(u64 from_tick) noexcept {
        extended.push_back(from_tick);
    }
};

std::string ReadSource(const char* relative) {
    std::ifstream file{std::filesystem::path{VIDEO_CORE_SOURCE_DIR} / relative, std::ios::binary};
    REQUIRE(file.is_open());
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// True when the nearest StreamTickExtension before `call` is still in scope at `call`.
bool ScopedBefore(const std::string& source, std::string_view call) {
    const size_t at = source.find(call);
    if (at == std::string::npos) {
        return false;
    }
    const size_t scope = source.rfind("StreamTickExtension extend_tick", at);
    if (scope == std::string::npos) {
        return false;
    }
    int depth = 0;
    for (size_t i = scope; i < at; ++i) {
        if (source[i] == '{') {
            ++depth;
        } else if (source[i] == '}' && --depth < 0) {
            return false;
        }
    }
    return true;
}
} // namespace

// #131: the draw and dispatch paths extend the ticks of allocations made before a mid-configure flush.
TEST_CASE("StreamTickExtension: extends from the tick recorded before configure when on",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, true};
        pool.tick = 2; // a scheduler flush during configure advances the tick
    }
    REQUIRE(pool.extended == std::vector<u64>{1});
}

TEST_CASE("StreamTickExtension: does not extend when the switch is off",
          "[video_core][stream_ring_extend_tick]") {
    TickPoolStub pool;
    {
        const Vulkan::StreamTickExtension extend_tick{pool, false};
        pool.tick = 2;
    }
    REQUIRE(pool.extended.empty());
}

// #140: the draw and dispatch paths, and their unlent twins, scope their configure calls.
TEST_CASE("RasterizerVulkan: every configure call extends the stream tick",
          "[video_core][stream_ring_extend_tick]") {
    const std::string source = ReadSource("renderer_vulkan/vk_rasterizer.cpp");
    for (const std::string_view call : {
             "pipeline->ConfigureDelta(is_indexed, output)",
             "pipeline->Configure(is_indexed, output)",
             "pipeline.ConfigureRender(draw.half, view)",
             "pipeline->Configure(*kepler_compute",
             "pipeline->ConfigureRender(dispatch.half",
         }) {
        INFO(call);
        CHECK(ScopedBefore(source, call));
    }
}

// #140: the scope check fails once the guard's block closes, and holds while the guard stays open.
TEST_CASE("RasterizerVulkan: the scope check tracks the guard's block",
          "[video_core][stream_ring_extend_tick]") {
    CHECK_FALSE(ScopedBefore("{\nStreamTickExtension extend_tick x;\n}\npipeline->Configure(a);\n",
                             "pipeline->Configure(a)"));
    CHECK(ScopedBefore("const auto r = [&] {\nStreamTickExtension extend_tick x;\n"
                       "return pipeline->Configure(a);\n}();",
                       "pipeline->Configure(a)"));
    CHECK(ScopedBefore("{\nStreamTickExtension extend_tick x;\nif (c) { y(); }\n"
                       "pipeline->Configure(a);\n}\n",
                       "pipeline->Configure(a)"));
}

// #140: the early exit of StagingBufferPool::ExtendTick takes no pool lock.
TEST_CASE("StagingBufferPool::ExtendTick: the early exit runs before the pool lock",
          "[video_core][stream_ring_extend_tick]") {
    const std::string source = ReadSource("renderer_vulkan/vk_staging_buffer_pool.cpp");
    const size_t begin =
        source.find("void StagingBufferPool::ExtendTick(u64 from_tick) noexcept {");
    REQUIRE(begin != std::string::npos);
    const size_t end = source.find("\n}\n", begin);
    REQUIRE(end != std::string::npos);
    const std::string body = source.substr(begin, end - begin);
    const size_t early_exit = body.find("<= from_tick");
    const size_t lock = body.find("LockSharedPool()");
    REQUIRE(early_exit != std::string::npos);
    REQUIRE(lock != std::string::npos);
    CHECK(early_exit < lock);
}
