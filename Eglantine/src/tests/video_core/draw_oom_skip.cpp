// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #121: a buffer allocation that runs out of device memory skips the draw or the upload
// it serves, and the process goes on. MemoryAllocator::CreateBuffer needs a Vulkan device, so
// the host check stands a failing allocation in for it: a callable that throws an error with
// the same VkResult. vk::Exception itself is not thrown here: its vtable lives in
// vulkan_wrapper.cpp, which video_core_tests does not link.

#include <chrono>

#include <catch2/catch_test_macros.hpp>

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
    REQUIRE(window.Pending().uploads == 0);
}

TEST_CASE("An upload whose buffer allocation runs out of device memory is skipped",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    bool uploaded = false;
    const bool ran = window.Run(Kind::Upload, [&] {
        FailingAllocation();
        uploaded = true;
    });
    REQUIRE_FALSE(ran);
    REQUIRE_FALSE(uploaded);
    REQUIRE(window.Pending().uploads == 1);
    REQUIRE(window.Pending().draws == 0);
}

TEST_CASE("A skip window counts until five seconds pass, then the next skip starts a new one",
          "[video_core][oom_skip]") {
    SkipWindow window{true};
    window.Note(Kind::Draw, start);
    window.Note(Kind::Upload, start + 1s);
    REQUIRE(window.Pending().draws == 1);
    REQUIRE(window.Pending().uploads == 1);

    window.Note(Kind::Draw, start + 6s);
    REQUIRE(window.Pending().draws == 1);
    REQUIRE(window.Pending().uploads == 0);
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
