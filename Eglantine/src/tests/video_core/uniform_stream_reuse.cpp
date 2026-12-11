// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "video_core/buffer_cache/uniform_stream_reuse.h"

namespace {
void Check(bool condition, const char* message) {
    INFO(message);
    REQUIRE(condition);
}

/// EDEN_NX2_PORT_PHASE13 is off by default: the direct window belongs to the switch alone.
struct Phase13Scope {
    Phase13Scope() {
        VideoCore::PortSwitches::g_phase13.store(true, std::memory_order_relaxed);
    }
    ~Phase13Scope() {
        VideoCore::PortSwitches::g_phase13.store(false, std::memory_order_relaxed);
    }
};

struct Memory {
    std::array<u8, 8192> bytes{};
    void ReadBlockUnsafe(u64 address, void* destination, u32 size) {
        Check(address + size <= bytes.size(), "read outside guest memory");
        std::memcpy(destination, bytes.data() + address, size);
    }
};

struct Runtime {
    struct StreamUniformRef {
        size_t allocation;
    };
    std::vector<std::vector<u8>> allocations;
    StreamUniformRef last{}, bound{};
    u64 tick{1};
    u64 CurrentTick() const {
        return tick;
    }
    StreamUniformRef LastStreamUniformRef() const {
        return last;
    }
    std::span<u8> BindMappedUniformBuffer(size_t, u32, u32 size) {
        allocations.emplace_back(size);
        last = bound = StreamUniformRef{allocations.size() - 1};
        return allocations.back();
    }
    void RebindStreamUniform(StreamUniformRef ref, u32 size) {
        Check(ref.allocation < allocations.size(), "reused a recycled allocation");
        Check(allocations[ref.allocation].size() >= size, "reused wrong allocation size");
        bound = ref;
    }
    void NextTick() {
        ++tick;
        allocations.clear();
    }
};

void CheckBound(const Runtime& runtime, const Memory& memory, u64 address, u32 size) {
    const auto& bytes = runtime.allocations.at(runtime.bound.allocation);
    Check(bytes.size() >= size &&
              std::memcmp(bytes.data(), memory.bytes.data() + address, size) == 0,
          "bound uniform data differs from guest memory");
}
} // namespace

TEST_CASE("Uniform stream reuse preserves data through mutation and session resets",
          "[video_core]") {
    using VideoCommon::BindSmallUniformReusing;
    Memory memory;
    Runtime runtime;
    VideoCommon::ResetUniformStreamReuse<Runtime>();
    auto bind = [&](size_t stage, u32 slot, u64 address, u32 size) {
        Check(BindSmallUniformReusing(runtime, memory, stage, slot, slot, address, size),
              "valid small uniform rejected");
        CheckBound(runtime, memory, address, size);
    };
    bind(0, 0, 0, 64);
    bind(0, 0, 0, 64);
    Check(runtime.allocations.size() == 1, "identical bytes were copied twice");
    memory.bytes[7] = 23;
    bind(0, 0, 0, 64);
    Check(runtime.allocations.size() == 2, "changed bytes reused stale data");
    bind(0, 1, 0, 64);
    bind(1, 0, 0, 64);
    Check(runtime.allocations.size() == 4, "stage or slot shared the wrong allocation");
    runtime.NextTick();
    bind(0, 0, 0, 64);
    Check(runtime.allocations.size() == 1, "a new command buffer reused an old allocation");
    VideoCommon::ResetUniformStreamReuse<Runtime>();
    bind(0, 0, 0, 64);
    Check(runtime.allocations.size() == 2, "session reset retained an old allocation");
    bind(4, 17, 0, 4096);
    const auto before = runtime.allocations.size();
    for (auto [stage, slot, size] :
         {std::array<u32, 3>{5, 0, 64}, {0, 18, 64}, {0, 0, 0}, {0, 0, 4097}}) {
        Check(!BindSmallUniformReusing(runtime, memory, stage, slot, slot, 0, size),
              "invalid uniform range did not use the fallback");
    }
    Check(runtime.allocations.size() == before, "fallback allocated stream memory");

    u32 random = 17;
    for (u32 index = 0; index < 10000; ++index) {
        random = random * 1664525U + 1013904223U;
        if (index % 37 == 0)
            runtime.NextTick();
        if (index % 503 == 0)
            VideoCommon::ResetUniformStreamReuse<Runtime>();
        const u32 size = 1 + random % 4096;
        const u64 address = (random >> 12) % (memory.bytes.size() - 4096);
        if (index % 3 == 0)
            memory.bytes[address + random % size] ^= u8{0x5a};
        const size_t stage = (random >> 20) % 5;
        const u32 slot = (random >> 24) % 18;
        bind(stage, slot, address, size);
        bind(stage, slot, address, size);
    }
}

TEST_CASE("Uniform stream reuse: Phase 13 skips the compare inside the direct window",
          "[video_core]") {
    using VideoCommon::BindSmallUniformReusing;
    using Reuse = VideoCommon::UniformStreamReuse<Runtime::StreamUniformRef>;
    const Phase13Scope phase13;
    Memory memory;
    Runtime runtime;
    VideoCommon::ResetUniformStreamReuse<Runtime>();
    constexpr u64 address = 128;
    constexpr u32 size = 256;
    const auto bind = [&] {
        Check(BindSmallUniformReusing(runtime, memory, 2, 3, 3, address, size),
              "valid small uniform rejected");
        CheckBound(runtime, memory, address, size);
        // Keeps rebind the slot's last allocation for the same range in this command buffer, and
        // their verify compares guest memory with the slot's bytes: both hold in every mode.
        Check(VideoCommon::KeptUniformMatches(runtime, 2, 3, address, size),
              "the last bind is not one a keep can rebind");
        Check(VideoCommon::KeptUniformHolds<Runtime>(memory, 2, 3, address, size),
              "the slot's bytes are not the last bind's");
    };
    // Phase13MissStreak binds with new bytes each: the last one enters the direct window.
    for (u32 i = 0; i < Reuse::Phase13MissStreak; ++i) {
        memory.bytes[address] = static_cast<u8>(i + 1);
        bind();
    }
    Check(runtime.allocations.size() == Reuse::Phase13MissStreak, "a changed bind was reused");
    // The window copies the next DirectBinds binds without comparing, even with unchanged bytes.
    for (u32 i = 0; i < Reuse::DirectBinds; ++i) {
        if (i % 2 == 0) {
            memory.bytes[address + 1] ^= u8{0x33};
        }
        bind();
    }
    Check(runtime.allocations.size() == Reuse::Phase13MissStreak + Reuse::DirectBinds,
          "a direct bind was reused");
    // The window is spent: the compare is back, and unchanged bytes reuse the last allocation.
    bind();
    Check(runtime.allocations.size() == Reuse::Phase13MissStreak + Reuse::DirectBinds,
          "unchanged bytes after the direct window were copied again");
    // A hit ends a streak: the compared binds below never reach the entry threshold.
    memory.bytes[address] ^= u8{0x5a};
    bind();
    bind();
    const size_t before = runtime.allocations.size();
    memory.bytes[address] ^= u8{0x5a};
    bind();
    bind();
    Check(runtime.allocations.size() == before + 1, "a streak survived a reused bind");
}

TEST_CASE("Uniform stream reuse: with Phase 13 off every bind compares", "[video_core]") {
    using VideoCommon::BindSmallUniformReusing;
    using Reuse = VideoCommon::UniformStreamReuse<Runtime::StreamUniformRef>;
    VideoCore::PortSwitches::g_phase13.store(false, std::memory_order_relaxed);
    Memory memory;
    Runtime runtime;
    VideoCommon::ResetUniformStreamReuse<Runtime>();
    constexpr u64 address = 128;
    constexpr u32 size = 256;
    const auto bind = [&] {
        Check(BindSmallUniformReusing(runtime, memory, 2, 3, 3, address, size),
              "valid small uniform rejected");
        CheckBound(runtime, memory, address, size);
    };
    // More changed binds in a row than any miss streak: none of them starts a direct window.
    constexpr u32 changed = Reuse::Phase13MissStreak + 8;
    for (u32 i = 0; i < changed; ++i) {
        memory.bytes[address] = static_cast<u8>(i + 1);
        bind();
    }
    Check(runtime.allocations.size() == changed, "a changed bind was reused");
    // Unchanged bytes reuse the last allocation: the compare ran on this bind.
    bind();
    Check(runtime.allocations.size() == changed, "the compare was skipped with Phase 13 off");
    // Changed bytes allocate again, also right after the reuse.
    memory.bytes[address] ^= u8{0x5a};
    bind();
    Check(runtime.allocations.size() == changed + 1, "a changed bind was reused");
}

TEST_CASE("Uniform stream reuse: prefix same_bytes reuse reports only compared prefix size",
          "[video_core]") {
    using Reuse = VideoCommon::UniformStreamReuse<Runtime::StreamUniformRef>;
    Memory memory;
    Runtime runtime;
    Reuse reuse;
    for (size_t i = 0; i < 256; ++i) {
        memory.bytes[256 + i] = static_cast<u8>(i * 7 + 3);
    }

    u32 kept_size = 0;
    REQUIRE(VideoCommon::BindSmallUniformReusing(reuse, runtime, memory, 0, 0, 0, 256, 256, true,
                                                 &kept_size));
    REQUIRE(kept_size == 256);

    // Mutate only the tail [256 + 200] and rebind a smaller prefix [256, 256 + 128).
    // same_bytes matches the prefix, so kept_size must be 128, never the old 256.
    memory.bytes[256 + 200] ^= u8{0xAA};
    REQUIRE(VideoCommon::BindSmallUniformReusing(reuse, runtime, memory, 0, 0, 0, 256, 128, true,
                                                 &kept_size));
    REQUIRE(kept_size == 128);
}
