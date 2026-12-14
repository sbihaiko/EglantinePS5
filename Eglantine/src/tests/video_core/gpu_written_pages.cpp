// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2.h"
#include "video_core/nx2_port_switches.h"

TEST_CASE("Nx2MayBeGpuWritten sees every page a GPU write marked", "[video_core][nx2]") {
    constexpr u64 page = u64{1} << Tegra::Nx2WrittenPageBits;
    constexpr u64 base = 0x10000000;
    Tegra::Nx2ClearGpuWrittenPages();
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base, 64 * page));

    Tegra::Nx2MarkGpuWritten(base + 3 * page + 100, 8);
    CHECK(Tegra::Nx2MayBeGpuWritten(base + 3 * page, 1));
    CHECK(Tegra::Nx2MayBeGpuWritten(base + 4 * page - 1, 1));
    CHECK(Tegra::Nx2MayBeGpuWritten(base, 3 * page + 1));
    CHECK(Tegra::Nx2MayBeGpuWritten(base + 3 * page - 4, 8));
    CHECK(Tegra::Nx2MayBeGpuWritten(base, 64 * page));
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base, 3 * page));
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base + 4 * page, 60 * page));
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base + 3 * page, 0));

    Tegra::Nx2MarkGpuWritten(base + 63 * page + page - 1, 2);
    CHECK(Tegra::Nx2MayBeGpuWritten(base + 64 * page, 1));
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base + 65 * page, page));

    const u64 bitmap_end = Tegra::g_nx2_gpu_written_pages.size() * 64 * page;
    CHECK(Tegra::Nx2MayBeGpuWritten(bitmap_end - 4, 8));
    CHECK(Tegra::Nx2MayBeGpuWritten(bitmap_end, page));
    CHECK(Tegra::Nx2MayBeGpuWritten(~u64{0} - 3, 8));

    Tegra::Nx2ClearGpuWrittenPages();
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(base, 64 * page));
}

TEST_CASE("Nx2MarkGpuWritten marks exactly the pages a range touches", "[video_core][nx2]") {
    constexpr u64 page = u64{1} << Tegra::Nx2WrittenPageBits;
    constexpr u64 base = 0x20000000;
    constexpr u64 first_word = base / page / 64;
    std::mt19937_64 rng{7};
    for (int round = 0; round < 200; ++round) {
        Tegra::Nx2ClearGpuWrittenPages();
        std::array<u64, 8> expected{};
        for (int write = 0; write < 3; ++write) {
            const u64 offset = rng() % (6 * 64 * page);
            const u64 size = 1 + rng() % (2 * 64 * page);
            Tegra::Nx2MarkGpuWritten(base + offset, size);
            for (u64 p = offset / page; p <= (offset + size - 1) / page; ++p) {
                expected[p / 64] |= u64{1} << (p % 64);
            }
        }
        for (u64 word = 0; word < expected.size(); ++word) {
            REQUIRE(Tegra::g_nx2_gpu_written_pages[first_word + word].load() == expected[word]);
        }
        REQUIRE(Tegra::g_nx2_gpu_written_pages[first_word - 1].load() == 0);
    }
    const u64 bitmap_pages = Tegra::g_nx2_gpu_written_pages.size() * 64;
    Tegra::Nx2MarkGpuWritten((bitmap_pages - 3) * page, 16 * page);
    CHECK(Tegra::g_nx2_gpu_written_pages.back().load() == u64{7} << 61);
    Tegra::Nx2ClearGpuWrittenPages();
}

TEST_CASE("Nx2MayBeGpuWritten word scan agrees with the bit scan", "[video_core][nx2]") {
    constexpr u64 page = u64{1} << Tegra::Nx2WrittenPageBits;
    constexpr u64 base = 0x30000000;
    // The range below stays inside these eight bitmap words, so the reference needs no clamp.
    constexpr u64 words = 8;
    std::mt19937_64 rng{11};
    for (int round = 0; round < 100; ++round) {
        Tegra::Nx2ClearGpuWrittenPages();
        // The reference marks exactly the pages a GPU write of the range touches, built here
        // from the writes, not from the scan under test.
        std::array<u64, words> expected{};
        for (int write = 0; write < 3; ++write) {
            const u64 offset = rng() % (6 * 64 * page);
            const u64 size = 1 + rng() % (2 * 64 * page);
            Tegra::Nx2MarkGpuWritten(base + offset, size);
            for (u64 p = offset / page; p <= (offset + size - 1) / page; ++p) {
                expected[p / 64] |= u64{1} << (p % 64);
            }
        }
        for (int query = 0; query < 200; ++query) {
            const u64 start = base + rng() % (5 * 64 * page);
            const u64 size = 1 + rng() % (3 * 64 * page);
            const u64 first = (start - base) / page;
            const u64 last = (start + size - 1 - base) / page;
            bool expected_hit = false;
            for (u64 p = first; p <= last; ++p) {
                expected_hit = expected_hit || ((expected[p / 64] >> (p % 64)) & 1) != 0;
            }
            REQUIRE(Tegra::Nx2MayBeGpuWrittenWithScan(start, size, false) == expected_hit);
            REQUIRE(Tegra::Nx2MayBeGpuWrittenWithScan(start, size, true) == expected_hit);
        }
    }

    Tegra::Nx2ClearGpuWrittenPages();
    Tegra::Nx2MarkGpuWritten(base + 64 * page, 1);
    for (const bool word_scan : {false, true}) {
        CHECK_FALSE(Tegra::Nx2MayBeGpuWrittenWithScan(base, 64 * page, word_scan));
        CHECK(Tegra::Nx2MayBeGpuWrittenWithScan(base + 63 * page, 2, word_scan));
        CHECK(Tegra::Nx2MayBeGpuWrittenWithScan(base + 64 * page, 1, word_scan));
        CHECK_FALSE(Tegra::Nx2MayBeGpuWrittenWithScan(base + 65 * page, 63 * page, word_scan));
    }
    Tegra::Nx2ClearGpuWrittenPages();
}

TEST_CASE("ReadSwitch reads EDEN_NX2_PORT_WRITTEN_WORDS into WrittenWords",
          "[video_core][nx2]") {
    // The switch is process-wide: put the environment back and read it again at the end, even
    // after a failed requirement, so the next case starts where this one found the switch.
    const char* const previous = std::getenv("EDEN_NX2_PORT_WRITTEN_WORDS");
    const std::optional<std::string> previous_value =
        previous != nullptr ? std::optional<std::string>{previous} : std::nullopt;
    SCOPE_EXIT {
        if (previous_value) {
            setenv("EDEN_NX2_PORT_WRITTEN_WORDS", previous_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_WRITTEN_WORDS");
        }
        VideoCore::PortSwitches::ReadSwitch();
    };

    setenv("EDEN_NX2_PORT_WRITTEN_WORDS", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE(VideoCore::PortSwitches::WrittenWords());

    setenv("EDEN_NX2_PORT_WRITTEN_WORDS", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::WrittenWords());

    unsetenv("EDEN_NX2_PORT_WRITTEN_WORDS");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::WrittenWords());
}
