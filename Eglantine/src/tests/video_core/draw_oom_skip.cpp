// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #121: a buffer allocation that runs out of device memory skips the draw it serves, and
// the process goes on. MemoryAllocator::CreateBuffer needs a Vulkan device, so the host check stands a failing allocation in for it: a callable that throws an error with
// the same VkResult. vk::Exception itself is not thrown here: its vtable lives in
// vulkan_wrapper.cpp, which video_core_tests does not link.

#include <chrono>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/logging.h"
#include "common/scope_exit.h"
#include "tests/common/test_log.h"
#include "video_core/renderer_vulkan/oom_skip.h"

using namespace std::chrono_literals;

namespace {

struct FakeVkError {
    VkResult result;
    [[nodiscard]] VkResult GetResult() const noexcept {
        return result;
    }
};

using Vulkan::OomSkip::Kind;
using SkipWindow = Vulkan::OomSkip::BasicWindow<FakeVkError>;

const SkipWindow::Clock::time_point start{};

void FailingAllocation() {
    throw FakeVkError{VK_ERROR_OUT_OF_DEVICE_MEMORY};
}

/// Routes the warnings of the OOM skip window into the in-memory log ring for one test.
class SkipLogRing {
public:
    SkipLogRing() {
        Tests::InitializeTestLog();
        Common::Log::SetRingCapacity(0);
        Common::Log::SetRingCapacity(256);
    }
    ~SkipLogRing() {
        Common::Log::SetRingCapacity(0);
    }
    static std::vector<std::string> Lines() {
        std::vector<std::string> lines;
        for (const auto& line : Common::Log::ReadRing(0)) {
            if (line.text.find("EDEN_OOM_SKIP") != std::string::npos) {
                lines.push_back(line.text);
            }
        }
        return lines;
    }
};

} // namespace

TEST_CASE("A draw whose buffer allocation runs out of device memory is skipped",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool drawn = false;
    const bool ran = window.Run(Kind::Draw, [&] {
        FailingAllocation();
        drawn = true;
    });
    REQUIRE_FALSE(ran);
    REQUIRE_FALSE(drawn);
    REQUIRE(window.Pending().draws == 1);
}

TEST_CASE("A skip window counts until five seconds pass, then the next skip starts a new one",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    window.Note(Kind::Draw, start);
    window.Note(Kind::Draw, start + 1s);
    REQUIRE(window.Pending().draws == 2);

    window.Note(Kind::Draw, start + 6s);
    REQUIRE(window.Pending().draws == 1);
}

TEST_CASE("Other Vulkan errors still propagate out of a skip window",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    REQUIRE_THROWS_AS(window.Run(Kind::Draw, [] {
        throw FakeVkError{VK_ERROR_OUT_OF_HOST_MEMORY};
    }), FakeVkError);
}

TEST_CASE("With the switch off a device memory failure propagates",
          "[video_core][oom_skip]") {
    SkipWindow window{false};
    REQUIRE_THROWS_AS(window.Run(Kind::Draw, FailingAllocation), FakeVkError);
}

TEST_CASE("The first skipped draw logs at once and the frame tick flushes its window",
          "[video_core][oom_skip]") {
    SkipLogRing ring;
    SkipWindow window{true};
    window.Note(Kind::Draw, start);
    REQUIRE(window.Pending().draws == 1);
    {
        const auto lines = SkipLogRing::Lines();
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].find("draws=1") != std::string::npos);
    }

    window.Note(Kind::Draw, start + 1s);
    window.Flush(start + 4s);
    CHECK(window.Pending().draws == 2);
    CHECK(SkipLogRing::Lines().size() == 1);

    window.Flush(start + 5s);
    CHECK(window.Pending().draws == 0);
    const auto lines = SkipLogRing::Lines();
    REQUIRE(lines.size() == 2);
    CHECK(lines[1].find("draws=2") != std::string::npos);
}

TEST_CASE("Flushing a window with one skip does not log it twice",
          "[video_core][oom_skip]") {
    SkipLogRing ring;
    SkipWindow window{true};
    window.Note(Kind::Draw, start);
    window.Flush(start + 5s);
    CHECK(window.Pending().draws == 0);
    CHECK(SkipLogRing::Lines().size() == 1);
}

TEST_CASE("A throw from inside the rasterizer draw path skips the draw and runs cleanup",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool prepared = false;
    bool cleaned = false;
    bool recorded = false;
    // RunDraw is the wrapper RasterizerVulkan::PrepareDraw calls. The host build cannot link the
    // Vulkan rasterizer, so this case stands in its draw body and throws from its preparation.
    const bool ran = Vulkan::OomSkip::RunDraw(window, [&] {
        prepared = true;
        SCOPE_EXIT {
            cleaned = true;
        };
        FailingAllocation();
        recorded = true;
    });
    REQUIRE_FALSE(ran);
    REQUIRE(prepared);
    REQUIRE(cleaned);
    REQUIRE_FALSE(recorded);
    REQUIRE(window.Pending().draws == 1);
}
// PlayUnlentDraw runs on the playing thread, so it skips through a window of its own: a Window
// keeps plain counts and is not safe to share between threads.
TEST_CASE("The playing thread's unlent draw skips a device memory failure and is not played",
          "[video_core][oom_skip]") {
    SkipWindow playing{true};
    bool drawn = false;
    REQUIRE_FALSE(Vulkan::OomSkip::RunDraw(playing, [&] {
        FailingAllocation();
        drawn = true;
    }));
    REQUIRE_FALSE(drawn);
    REQUIRE(playing.Pending().draws == 1);
}

// RasterizerVulkan::Draw hands its GpuSplit unlend to DrawUnlendOrLend. The host build cannot link
// the rasterizer, so these cases drive the same helper with the unlend and the lend as lambdas.
TEST_CASE("A GpuSplit draw whose unlend runs out of device memory is skipped and not lent",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool lent = false;
    Vulkan::OomSkip::DrawUnlendOrLend(
        window,
        [] {
            FailingAllocation();
            return true;
        },
        [&] { lent = true; });
    CHECK_FALSE(lent);
    REQUIRE(window.Pending().draws == 1);
}

TEST_CASE("A GpuSplit draw that unlends is not lent", "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool lent = false;
    Vulkan::OomSkip::DrawUnlendOrLend(window, [] { return true; }, [&] { lent = true; });
    CHECK_FALSE(lent);
    CHECK(window.Pending().draws == 0);
}

TEST_CASE("A GpuSplit draw that does not unlend is lent", "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool lent = false;
    Vulkan::OomSkip::DrawUnlendOrLend(window, [] { return false; }, [&] { lent = true; });
    CHECK(lent);
    CHECK(window.Pending().draws == 0);
}

