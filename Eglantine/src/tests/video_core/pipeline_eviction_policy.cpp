// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstddef>
#include <optional>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/pipeline_eviction_policy.h"

using Vulkan::DefaultKeptPipelines;
using Vulkan::KeptPipelinesForMemory;
using Vulkan::KeptPipelinesSwitchValue;
using Vulkan::KeptPipelinesWithSwitch;
using Vulkan::MaxPipelineSwitchValue;
using Vulkan::MaxUnusedPrebuiltPipelines;
using Vulkan::PipelinesToEvict;
using Vulkan::PipelineSwitchValue;
using Vulkan::PrebuildLimit;
using Vulkan::PrebuildLimitWithSwitch;
using Vulkan::PrebuildStartsWithBootBuilds;

TEST_CASE("Nothing is evicted at or under the kept limit", "[video_core][pipeline_eviction]") {
    std::vector<u64> last_uses(1900);
    for (size_t i = 0; i < last_uses.size(); ++i) {
        last_uses[i] = i + 1;
    }
    REQUIRE(PipelinesToEvict(last_uses, 1900, DefaultKeptPipelines).empty());
    REQUIRE(PipelinesToEvict(last_uses, DefaultKeptPipelines, DefaultKeptPipelines).empty());
    REQUIRE(PipelinesToEvict({}, 0, DefaultKeptPipelines).empty());
}

TEST_CASE("Past the limit only the oldest go, back down to the limit",
          "[video_core][pipeline_eviction]") {
    // 5,000 built, all evictable, listed newest first: the 904 oldest go.
    std::vector<u64> last_uses(5000);
    for (size_t i = 0; i < last_uses.size(); ++i) {
        last_uses[i] = 10'000 - i;
    }
    const auto evicted = PipelinesToEvict(last_uses, 5000, DefaultKeptPipelines);
    REQUIRE(evicted.size() == 5000 - DefaultKeptPipelines);
    for (size_t i = 0; i < evicted.size(); ++i) {
        REQUIRE(evicted[i] == last_uses.size() - 1 - i);
    }
}

TEST_CASE("Never-used prebuilt pipelines (frame 0) go first, ties in order",
          "[video_core][pipeline_eviction]") {
    const std::vector<u64> last_uses{500, 0, 200, 0, 900};
    REQUIRE(PipelinesToEvict(last_uses, 7, 4) == std::vector<size_t>{1, 3, 2});
}

TEST_CASE("Recently used pipelines count toward the limit but are never picked",
          "[video_core][pipeline_eviction]") {
    // 4,100 built but only 3 are old enough to evict: all 3 go, the limit is left exceeded.
    const std::vector<u64> last_uses{1, 2, 3};
    REQUIRE(PipelinesToEvict(last_uses, 4100, DefaultKeptPipelines) ==
            std::vector<size_t>{0, 1, 2});
}

TEST_CASE("The kept limit is a quarter of the RAM", "[video_core][pipeline_eviction]") {
    constexpr u64 GiB = u64{1} << 30;
    REQUIRE(KeptPipelinesForMemory(0) == DefaultKeptPipelines);
    REQUIRE(KeptPipelinesForMemory(4 * GiB) == 3495);
    REQUIRE(KeptPipelinesForMemory(8 * GiB) == 6990);
    REQUIRE(KeptPipelinesForMemory(16 * GiB) == 13981);
    REQUIRE(KeptPipelinesForMemory(32 * GiB) == 27962);
}

TEST_CASE("The prebuild holds what the kept limit leaves past the boot builds",
          "[video_core][pipeline_eviction]") {
    REQUIRE(PrebuildLimit(KeptPipelinesForMemory(u64{32} << 30), 5000) == 27962 - 5000);
    REQUIRE(PrebuildLimit(DefaultKeptPipelines, DefaultKeptPipelines) == 0);
    REQUIRE(PrebuildLimit(DefaultKeptPipelines, 9000) == 0);
    REQUIRE(PrebuildLimit(DefaultKeptPipelines, 0) == DefaultKeptPipelines);
    // Without a kept limit (Android), as many as eviction keeps unused
    REQUIRE(PrebuildLimit(0, 1500) == MaxUnusedPrebuiltPipelines);
}

TEST_CASE("EDEN_PIPELINE_KEEP and EDEN_PIPELINE_PREBUILD count only from a leading digit",
          "[video_core][pipeline_eviction]") {
    REQUIRE_FALSE(PipelineSwitchValue(nullptr).has_value());
    REQUIRE_FALSE(PipelineSwitchValue("").has_value());
    REQUIRE_FALSE(PipelineSwitchValue(" 12").has_value());
    REQUIRE_FALSE(PipelineSwitchValue("-5").has_value());
    REQUIRE(PipelineSwitchValue("0").value() == 0);
    REQUIRE(PipelineSwitchValue("3000").value() == 3000);
    REQUIRE(PipelineSwitchValue("3000 pipelines").value() == 3000);
    REQUIRE(PipelineSwitchValue("18446744073709551616").value() == MaxPipelineSwitchValue);
}

TEST_CASE("EDEN_PIPELINE_KEEP takes the place of the kept limit, and the prebuild follows it",
          "[video_core][pipeline_eviction]") {
    // Off (0): the limit the memory gives
    REQUIRE(KeptPipelinesWithSwitch(55'978, 0) == 55'978);
    REQUIRE(KeptPipelinesWithSwitch(55'978, 3000) == 3000);
    // The console's boot built 1,885 pipelines: 3,000 kept leave the prebuild 1,115
    REQUIRE(PrebuildLimit(KeptPipelinesWithSwitch(55'978, 3000), 1885) == 1115);
    REQUIRE(PrebuildLimit(KeptPipelinesWithSwitch(55'978, 1000), 1885) == 0);
}

TEST_CASE("EDEN_PIPELINE_KEEP keeps at most 5,000 pipelines by default and 0 turns it off",
          "[video_core][pipeline_eviction]") {
    const size_t by_memory = KeptPipelinesForMemory(u64{32} << 30);
    REQUIRE(by_memory == 27'962);
    // Unset, empty or not a number: the 5,000 default, not the limit the RAM gives
    const size_t kept = KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue(nullptr));
    REQUIRE(kept == 5000);
    REQUIRE(KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue("")) == 5000);
    REQUIRE(KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue("off")) == 5000);
    // 0: the bound is off and the memory gives the limit, as before
    REQUIRE(KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue("0")) == by_memory);
    // An explicit value wins
    REQUIRE(KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue("3000")) == 3000);
    REQUIRE(KeptPipelinesWithSwitch(by_memory, KeptPipelinesSwitchValue("12000")) == 12000);
    // The prebuild follows the default limit: 5,000 kept and 1,885 boot builds leave 3,115
    REQUIRE(PrebuildLimit(kept, 1885) == 3115);
    // 6,000 built, all evictable: the 1,000 oldest go and 5,000 stay
    std::vector<u64> last_uses(6000);
    for (size_t i = 0; i < last_uses.size(); ++i) {
        last_uses[i] = i + 1;
    }
    const auto evicted = PipelinesToEvict(last_uses, 6000, kept);
    REQUIRE(evicted.size() == 1000);
    REQUIRE(evicted[0] == 0);
    REQUIRE(evicted[999] == 999);
}

TEST_CASE("EDEN_PIPELINE_PREBUILD only lowers the prebuild limit",
          "[video_core][pipeline_eviction]") {
    REQUIRE(PrebuildLimitWithSwitch(54'093, std::nullopt) == 54'093);
    REQUIRE(PrebuildLimitWithSwitch(54'093, size_t{0}) == 0);
    REQUIRE(PrebuildLimitWithSwitch(54'093, size_t{500}) == 500);
    REQUIRE(PrebuildLimitWithSwitch(300, size_t{500}) == 300);
}

TEST_CASE("The prebuild waits for the load's driver cache saves where reads race builds",
          "[video_core][pipeline_eviction]") {
    REQUIRE(PrebuildStartsWithBootBuilds(false, false));
    // After the precache, as its jobs would queue ahead of the precache's
    REQUIRE_FALSE(PrebuildStartsWithBootBuilds(true, false));
    // Intel's Windows driver: a prebuild build running into the cache while the end-of-load save
    // reads it crashes the driver, so the save would have to be skipped
    REQUIRE_FALSE(PrebuildStartsWithBootBuilds(false, true));
    REQUIRE_FALSE(PrebuildStartsWithBootBuilds(true, true));
}
