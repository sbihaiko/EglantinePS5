// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

#include "common/common_types.h"

namespace Vulkan {

/// Built graphics pipelines kept when the memory query fails.
inline constexpr size_t DefaultKeptPipelines = 4096;

/// Host memory one built graphics pipeline holds, rounded up: building OoT's 12,900 cached
/// pipelines at boot added 3.4 GiB of committed memory (~0.27 MiB each, NVIDIA).
inline constexpr u64 PipelineBytes = 300 * 1024;

/// Built graphics pipelines kept on a machine with `total_memory` bytes of RAM before unused ones
/// are destroyed: as many as fit in a quarter of it (8 GiB: 6,990; 32 GiB: 27,962). A failed
/// memory query (`total_memory` 0) gives DefaultKeptPipelines.
constexpr size_t KeptPipelinesForMemory(u64 total_memory) {
    if (total_memory == 0) {
        return DefaultKeptPipelines;
    }
    return static_cast<size_t>(total_memory / 4 / PipelineBytes);
}

/// Without a kept limit (`kept` 0, Android), prebuilt pipelines no draw has used stay up to this
/// budget (~0.9 GB of driver memory): evicting them throws the prebuild away (OoT: 1174 of 1346
/// evicted on the title screen, 684 rebuilt in 10 s on entering the field).
inline constexpr size_t MaxUnusedPrebuiltPipelines = 2000;

/// Cached pipelines the background prebuild may hold built until a draw takes them: what the kept
/// limit leaves past the `boot_built` pipelines the boot builds, or MaxUnusedPrebuiltPipelines
/// without a kept limit.
constexpr size_t PrebuildLimit(size_t kept, size_t boot_built) {
    if (kept == 0) {
        return MaxUnusedPrebuiltPipelines;
    }
    return kept - std::min(kept, boot_built);
}

/// (EglantinePS5) The most an EDEN_PIPELINE_KEEP or EDEN_PIPELINE_PREBUILD switch counts.
inline constexpr size_t MaxPipelineSwitchValue = 1'000'000;

/// (EglantinePS5) The number an EDEN_PIPELINE_KEEP or EDEN_PIPELINE_PREBUILD switch holds: its
/// leading decimal digits, at most MaxPipelineSwitchValue. Nothing when the variable is unset
/// (`value` null) or does not start with a digit: the switch is off then.
constexpr std::optional<size_t> PipelineSwitchValue(const char* value) {
    if (value == nullptr || *value < '0' || *value > '9') {
        return std::nullopt;
    }
    size_t number = 0;
    for (; *value >= '0' && *value <= '9'; ++value) {
        number = std::min(number * 10 + static_cast<size_t>(*value - '0'), MaxPipelineSwitchValue);
    }
    return number;
}
static_assert(!PipelineSwitchValue(nullptr).has_value());
static_assert(!PipelineSwitchValue("").has_value());
static_assert(!PipelineSwitchValue("off").has_value());
static_assert(!PipelineSwitchValue("-1").has_value());
static_assert(PipelineSwitchValue("0") == size_t{0});
static_assert(PipelineSwitchValue("3000") == size_t{3000});
static_assert(PipelineSwitchValue("99999999999999999999999") == MaxPipelineSwitchValue);

/// (EglantinePS5) The kept limit EDEN_PIPELINE_KEEP gives when unset or not a number: 5,000
/// built graphics pipelines. Reiixan/Lichii b16a8601f7 keeps at most 5,000 and reported 1.4 GiB
/// less driver memory in Ocarina of Time, with no rebuild stutter over sessions of 94 and 124
/// minutes.
inline constexpr size_t DefaultKeptPipelinesSwitch = 5000;

/// (EglantinePS5) The kept limit with EDEN_PIPELINE_KEEP: `asked` pipelines, or `by_memory` when
/// the switch is off (`asked` 0).
constexpr size_t KeptPipelinesWithSwitch(size_t by_memory, size_t asked) {
    return asked != 0 ? asked : by_memory;
}

/// (EglantinePS5) The limit EDEN_PIPELINE_KEEP reads from `value`: DefaultKeptPipelinesSwitch
/// when unset or not a number, 0 when off (the memory gives the limit), otherwise what it asks.
constexpr size_t KeptPipelinesSwitchValue(const char* value) {
    return PipelineSwitchValue(value).value_or(DefaultKeptPipelinesSwitch);
}

/// (EglantinePS5) The prebuild limit with EDEN_PIPELINE_PREBUILD: the switch only lowers `limit`
/// (PrebuildLimit), and 0 admits no pipeline. Without `asked` the limit stays.
constexpr size_t PrebuildLimitWithSwitch(size_t limit, std::optional<size_t> asked) {
    return asked ? std::min(limit, *asked) : limit;
}
// Both off: the limits as they were. The console's boot (55,978 kept, 1,885 boot builds) had a
// prebuild limit of 54,093; 3,000 kept leave it 1,115, and EDEN_PIPELINE_PREBUILD=0 leaves none.
static_assert(KeptPipelinesWithSwitch(55'978, 0) == 55'978);
static_assert(KeptPipelinesWithSwitch(55'978, KeptPipelinesSwitchValue(nullptr)) == 5000);
static_assert(KeptPipelinesWithSwitch(55'978, KeptPipelinesSwitchValue("off")) == 5000);
static_assert(KeptPipelinesWithSwitch(55'978, KeptPipelinesSwitchValue("0")) == 55'978);
static_assert(KeptPipelinesWithSwitch(55'978, KeptPipelinesSwitchValue("3000")) == 3000);
static_assert(PrebuildLimitWithSwitch(PrebuildLimit(55'978, 1885), std::nullopt) == 54'093);
static_assert(PrebuildLimit(KeptPipelinesWithSwitch(55'978, 3000), 1885) == 1115);
static_assert(PrebuildLimitWithSwitch(54'093, size_t{0}) == 0);
static_assert(PrebuildLimitWithSwitch(300, size_t{500}) == 300);

/// Whether a boot load starts the background prebuild before waiting for its boot builds, so the
/// two run together. With a precache it starts after it, as its jobs would queue ahead of the
/// precache's. Where reading the driver pipeline cache during a build crashes (Intel's Windows
/// driver), it starts after the load's driver cache saves, which then run with no build in flight:
/// otherwise those builds reach the file only at a clean close.
constexpr bool PrebuildStartsWithBootBuilds(bool precache, bool cache_read_races_builds) {
    return !precache && !cache_read_races_builds;
}

/// Picks which unused pipelines to destroy so that at most `kept` stay built.
/// @param last_uses Frame each candidate was last used (0 for a prebuilt one no draw has used).
///                  Candidates are built pipelines old enough to evict and not the current one.
/// @param built     Built graphics pipelines in the cache, candidates included.
/// @param kept      How many built pipelines to keep.
/// @return Indices into `last_uses`, least recently used first (ties in input order): only as
///         many as it takes to get back to `kept`, or every candidate when that is not enough.
inline std::vector<size_t> PipelinesToEvict(std::span<const u64> last_uses, size_t built,
                                            size_t kept) {
    if (built <= kept) {
        return {};
    }
    std::vector<size_t> order(last_uses.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::ranges::stable_sort(order, [&](size_t a, size_t b) { return last_uses[a] < last_uses[b]; });
    order.resize(std::min(built - kept, order.size()));
    return order;
}

} // namespace Vulkan
