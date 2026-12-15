// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2_port_switches.h"

namespace {

/// Arms EDEN_NX2_PORT_BACK_RELOAD the way a user does, through the environment and the central
/// switch read, and puts both back when the case ends, even after a failed requirement: a switch
/// read is process-wide, so a case that leaves it set changes the next case.
class ScopedBackReload {
public:
    ScopedBackReload() {
        if (const char* const previous = std::getenv("EDEN_NX2_PORT_BACK_RELOAD");
            previous != nullptr) {
            saved = previous;
        }
        setenv("EDEN_NX2_PORT_BACK_RELOAD", "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ~ScopedBackReload() {
        if (saved) {
            setenv("EDEN_NX2_PORT_BACK_RELOAD", saved->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_PORT_BACK_RELOAD");
        }
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedBackReload(const ScopedBackReload&) = delete;
    ScopedBackReload& operator=(const ScopedBackReload&) = delete;

private:
    std::optional<std::string> saved;
};

} // namespace

// EDEN_NX2_PORT_BACK_RELOAD (#123): a back that caught up with the published position reloads it
// after an entry. The reload feeds the ring-space handback below it, as in Lichii 53e049bf50: a
// position that grew keeps the batch in the loop, and one that stayed ends the batch, where the
// path after the loop seals and stores the final position.
TEST_CASE("A caught-up back reloads the published position behind EDEN_NX2_PORT_BACK_RELOAD",
          "[video_core][gpu_split][back_reload]") {
    const ScopedBackReload armed;
    REQUIRE(VideoCore::PortSwitches::BackReload());
    const bool back_reload = VideoCore::PortSwitches::BackReload();

    // Caught up: the back holds every entry the front published so far.
    constexpr u64 read_position = 4096;
    constexpr u64 available = 4096;
    CHECK(VideoCommon::Nx2BackReloadsCaughtUp(back_reload, read_position, available));
    // Off, the back stops at the position it loaded before the loop.
    CHECK_FALSE(VideoCommon::Nx2BackReloadsCaughtUp(false, read_position, available));
    // An entry still in the batch: no reload, the loop has work to run at once.
    CHECK_FALSE(VideoCommon::Nx2BackReloadsCaughtUp(back_reload, read_position, available + 8));
}

TEST_CASE("A reloaded position feeds the ring-space handback over a caught-up ring",
          "[video_core][gpu_split][back_reload]") {
    const ScopedBackReload armed;
    REQUIRE(VideoCore::PortSwitches::BackReload());
    const bool back_reload = VideoCore::PortSwitches::BackReload();
    // The front never waits in this trace: the 4096-word stride alone makes the handback due.
    constexpr u64 wait_target = u64{1} << 20;

    // The batch caught up at 4096 words, where the handback is due (last_store is 0).
    u64 read_position = 4096;
    u64 available = 4096;
    u64 last_store = 0;
    u64 stored = 0;

    // The reload runs before the handback: the front published 64 more entries.
    REQUIRE(VideoCommon::Nx2BackReloadsCaughtUp(back_reload, read_position, available));
    available = read_position + 64;
    // The reloaded position feeds the same test: the handback is due and the batch still has
    // entries, so the back stores 4096 and keeps going to 4160.
    REQUIRE(
        VideoCommon::Nx2BackHandsBackRingSpace(read_position, available, last_store, wait_target));
    stored = read_position;
    last_store = read_position;

    // The batch runs to the end and catches up again. The reload finds no more work, so the
    // handback stays off, the loop exits, and the path after the loop stores 4160.
    read_position = available;
    REQUIRE(VideoCommon::Nx2BackReloadsCaughtUp(back_reload, read_position, available));
    available = read_position;
    CHECK_FALSE(
        VideoCommon::Nx2BackHandsBackRingSpace(read_position, available, last_store, wait_target));

    CHECK(stored == 4096);
    CHECK(last_store == 4096);
    CHECK(read_position == 4160);
}

TEST_CASE("The ring-space handback keeps the base rule", "[video_core][gpu_split][back_reload]") {
    constexpr u64 wait_target = u64{1} << 20;

    // 4096 words since the last store: hand back while the batch still has entries.
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(4096, 4160, 0, wait_target));
    // The front waits for this position: hand back now, below the stride too.
    CHECK(VideoCommon::Nx2BackHandsBackRingSpace(100, 164, 0, 100));
    // Neither the stride nor the target came: keep the batch going and store nothing.
    CHECK_FALSE(VideoCommon::Nx2BackHandsBackRingSpace(100, 164, 0, wait_target));
    // Caught up: the batch ends here, and the path after the loop stores the final position.
    CHECK_FALSE(VideoCommon::Nx2BackHandsBackRingSpace(4160, 4160, 0, wait_target));
}

TEST_CASE("SettledWordAt scans GPU-written pages only when its answer is used",
          "[video_core][gpu_split][acquire]") {
    using VideoCommon::Nx2AcquireChecksGpuWritten;
    // No other write is unsettled: the scan decides whether the word settled.
    CHECK(Nx2AcquireChecksGpuWritten(false, false));
    CHECK(Nx2AcquireChecksGpuWritten(false, true));
    // Another write is unsettled and the caller asks for a cache-only value: the answer is used.
    CHECK(Nx2AcquireChecksGpuWritten(true, true));
    // Another write is unsettled and no cache-only value is wanted: the result changes nothing.
    CHECK_FALSE(Nx2AcquireChecksGpuWritten(true, false));
}
