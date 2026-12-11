// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// EDEN_HEAP_CAP_MB (issue #19): the fault-injection ceiling that makes the heap's recovery path
// provable in a console session of minutes instead of the 25 minutes of play that ran the pool
// out on 2026-12-08. The heap grows from the same pool budget as the guest's memory: the cap is
// spent by the heap's committed range and by the guest's committed memory. While the guest fills
// the budget a growth is refused; the new-handler's recovery pages guest memory out of the pool
// (the guest's committed bytes go down); the retry takes the piece.
//
// This host check lives with the video_core tests because video_core_tests is the target the
// release gate builds and runs. The guest memory service's page-out path is PS5 only, so the
// recovery's answer is a test double: it gives a real guest range back, which is the one effect
// of a page-out that the cap measures (guest_committed).

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

#include <unistd.h>

#include "headless/heap_recover.h"
#include "src/heap_cap.h"

namespace Common {
void* ReserveMemoryRange(std::size_t size) noexcept;
bool CommitMemoryRangeFrom(void* address, std::size_t size, bool high) noexcept;
int DecommitMemoryRange(void* address, std::size_t size) noexcept;
void ReleaseMemoryRange(void* address, std::size_t size) noexcept;
void* AllocateGuestMemoryWhereUsed(std::size_t size) noexcept;
void CommitGuestMemory(std::uint64_t offset, std::size_t bytes) noexcept;
void FreeGuestMemory(void* base, std::size_t size) noexcept;
void GuestMemoryUsage(std::size_t* span, std::size_t* held) noexcept;
} // namespace Common

namespace {

constexpr std::size_t MiB = std::size_t{1} << 20;

void* guest_base = nullptr;
std::size_t guest_size = 0;

// The memory service's answer to the new-handler: page the guest's memory out of the pool. The
// console's pack path gives one slot's block at a time back and keeps the range; giving the whole
// range back is the same effect on the pool budget. Returns the bytes given back, as the service
// returns what its packing freed.
std::size_t PageGuestOut(std::size_t) noexcept {
    Common::FreeGuestMemory(guest_base, guest_size);
    return guest_size;
}

std::size_t GuestHeld() {
    std::size_t span = 0, held = 0;
    Common::GuestMemoryUsage(&span, &held);
    return held;
}

// Everything written to descriptor 2 while `run` runs: the service and the allocator report with
// write(2, ...) on the host, and the new-handler's line goes to stderr.
std::string CaptureStderr(const std::function<void()>& run) {
    std::fflush(nullptr);
    FILE* const capture = std::tmpfile();
    REQUIRE(capture != nullptr);
    const int target = fileno(capture);
    REQUIRE(target >= 0);
    const int saved = dup(fileno(stderr));
    REQUIRE(saved >= 0);
    REQUIRE(dup2(target, fileno(stderr)) >= 0);
    run();
    std::fflush(stderr);
    REQUIRE(dup2(saved, fileno(stderr)) >= 0);
    close(saved);
    std::rewind(capture);
    std::string text;
    char buffer[4096];
    for (std::size_t read = std::fread(buffer, 1, sizeof(buffer), capture); read != 0;
         read = std::fread(buffer, 1, sizeof(buffer), capture)) {
        text.append(buffer, read);
    }
    std::fclose(capture);
    return text;
}

} // Anonymous namespace

TEST_CASE("A heap cap refuses growth until the recovery pages guest memory out",
          "[heap_cap][issue19]") {
    constexpr std::size_t cap = 64 * MiB;

    // The app reads the switch once at start (headless/main.cpp calls the same function).
    REQUIRE(setenv("EDEN_HEAP_CAP_MB", "64", 1) == 0);

    // The guest holds the whole budget: the pool an area load leaves full.
    guest_size = cap;
    guest_base = Common::AllocateGuestMemoryWhereUsed(guest_size);
    REQUIRE(guest_base != nullptr);
    Common::CommitGuestMemory(0, guest_size);
    REQUIRE(GuestHeld() == cap);

    void* const range = Common::ReserveMemoryRange(4 * cap);
    REQUIRE(range != nullptr);

    bool taken = true;
    bool retried = false;
    std::size_t back = 0;
    const std::string log = CaptureStderr([&] {
        eden_heap_cap_start();
        // The pool budget is spent by the guest: the heap's growth is refused.
        taken = Common::CommitMemoryRangeFrom(range, 32 * MiB, true);
        // The new-handler's round pages guest memory out and names what came back.
        back = Eden::HeapRecovery::Round(32 * MiB, PageGuestOut, nullptr, nullptr);
        // The retry has room under the cap now.
        retried = Common::CommitMemoryRangeFrom(range, 32 * MiB, true);
    });

    REQUIRE_FALSE(taken);
    REQUIRE(back == cap);
    REQUIRE(retried);
    REQUIRE(log.find("EDEN_HEAP_CAP mib=64\n") != std::string::npos);
    REQUIRE(log.find("EDEN_HEAP_RECOVER requested=33554432 back=67108864\n") != std::string::npos);

    // The retry's memory is real and writable.
    std::memset(range, 0x5a, 32 * MiB);

    // The heap's own take counts against the same budget: with the guest gone and 32 MiB held,
    // 48 MiB more would pass the 64 MiB cap, and no recovery can change that (no guest memory is
    // left to give back). This is the genuinely full pool, the state the cap must not hide.
    REQUIRE_FALSE(Common::CommitMemoryRangeFrom(static_cast<unsigned char*>(range) + 32 * MiB,
                                                48 * MiB, true));

    REQUIRE(Common::DecommitMemoryRange(range, 32 * MiB) == 1);
    Common::ReleaseMemoryRange(range, 4 * cap);
}
