// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #132 item 7: WRITTEN_WORDS and OWED_FLAT used to latch when their code first ran, before
// ReadSwitch could see the environment. A switch read after construction must take effect.

#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2.h"
#include "video_core/nx2_owed_words.h"
#include "video_core/nx2_port_switches.h"

namespace {

class ScopedSwitches {
public:
    ScopedSwitches()
        : written_words{Saved("EDEN_NX2_PORT_WRITTEN_WORDS")},
          phase10{Saved("EDEN_NX2_PORT_PHASE10")},
          owed_flat{Saved("EDEN_NX2_PORT_OWED_FLAT")} {}
    ~ScopedSwitches() {
        Restore("EDEN_NX2_PORT_WRITTEN_WORDS", written_words);
        Restore("EDEN_NX2_PORT_PHASE10", phase10);
        Restore("EDEN_NX2_PORT_OWED_FLAT", owed_flat);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedSwitches(const ScopedSwitches&) = delete;
    ScopedSwitches& operator=(const ScopedSwitches&) = delete;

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
    static void Set(const char* name, const char* value) {
        if (value != nullptr) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }

private:
    std::optional<std::string> written_words;
    std::optional<std::string> phase10;
    std::optional<std::string> owed_flat;
};

} // namespace

TEST_CASE("Nx2MayBeGpuWritten follows EDEN_NX2_PORT_WRITTEN_WORDS after ReadSwitch",
          "[video_core][nx2][switch_order]") {
    const ScopedSwitches scope;
    ScopedSwitches::Set("EDEN_NX2_PORT_WRITTEN_WORDS", "0");
    REQUIRE_FALSE(VideoCore::PortSwitches::WrittenWords());
    REQUIRE_FALSE(Tegra::Nx2MayBeGpuWrittenWordScan());

    ScopedSwitches::Set("EDEN_NX2_PORT_WRITTEN_WORDS", "1");
    REQUIRE(VideoCore::PortSwitches::WrittenWords());
    CHECK(Tegra::Nx2MayBeGpuWrittenWordScan());
    Tegra::Nx2ClearGpuWrittenPages();
    CHECK_FALSE(Tegra::Nx2MayBeGpuWritten(0x10000000, 4));
}

TEST_CASE("Owed words read EDEN_NX2_PORT_OWED_FLAT after ReadSwitch",
          "[video_core][nx2][switch_order]") {
    const ScopedSwitches scope;
    ScopedSwitches::Set("EDEN_NX2_PORT_PHASE10", "0");
    ScopedSwitches::Set("EDEN_NX2_PORT_OWED_FLAT", "0");
    Tegra::Nx2ListIndirect::OwedWords owed;
    CHECK(owed.FlatLimit() == 8);

    ScopedSwitches::Set("EDEN_NX2_PORT_PHASE10", "1");
    ScopedSwitches::Set("EDEN_NX2_PORT_OWED_FLAT", "1");
    constexpr DAddr base = 0x10000;
    for (u32 i = 0; i < 20; ++i) {
        owed.Note(base + 0x100 * i, i, 1);
    }
    CHECK(owed.FlatLimit() == 32);
    CHECK(owed.OverlapsOnBack(base + 0x100 * 19, 4));
    CHECK(owed.OverlapsOnBack(base + 0x100 * 7 + 2, 1));
    CHECK_FALSE(owed.OverlapsOnBack(base + 0x100 * 7 + 4, 1));
    CHECK_FALSE(owed.OverlapsOnBack(base + 0x100 * 20, 0x100));

    ScopedSwitches::Set("EDEN_NX2_PORT_OWED_FLAT", "0");
    CHECK(owed.FlatLimit() == 8);
}
