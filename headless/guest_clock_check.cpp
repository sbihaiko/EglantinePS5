// SPDX-License-Identifier: GPL-3.0-or-later
// The guest clock's rate latch (guest_clock.h): RateFor stays as it was, and RateAfter recovers a
// rate that fell when the frames read on time in guest time.
#include "guest_clock.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

namespace {
using Eden::GuestClock::kLowest;
using Eden::GuestClock::kOne;
using Eden::GuestClock::RateAfter;
using Eden::GuestClock::RateFor;

constexpr std::uint64_t kTarget = 2 * 16'666'667ull;  // two refreshes: 33.33 ms
constexpr std::uint32_t kStep = kOne / 100;

// The smallest period whose guest reading is at least `guest` at `rate` (16.16 fixed point).
constexpr std::uint64_t PeriodForGuest(std::uint64_t guest, std::uint32_t rate) {
    return ((guest << 16) + rate - 1) / rate;
}
} // namespace

int main() {
    // RateFor unchanged: on time is kOne, 39.2 ms at 33.33 ms is kLowest, 34 ms is about 0.96.
    assert(RateFor(kTarget, kTarget) == kOne);
    assert(RateFor(39'200'000, kTarget) == kLowest);
    const std::uint32_t near = RateFor(34'000'000, kTarget);
    assert(near < kOne);
    assert(near >= kOne * 96 / 100 && near <= kOne * 97 / 100);
    std::puts("Guest clock: RateFor unchanged PASS");

    // Recovery off keeps the latch: 39.2 ms still reads late and kLowest stays.
    assert(RateAfter(39'200'000, kTarget, kLowest, false) == kLowest);
    assert(RateAfter(39'200'000, kTarget, kLowest, false) == RateFor(39'200'000, kTarget));
    std::puts("Guest clock: recovery off keeps the latch PASS");

    // Recovery on: 39.2 ms reads on time in guest time at kLowest and raises one step.
    assert(RateAfter(39'200'000, kTarget, kLowest, true) == kLowest + kStep);
    // An on-time period raises at most one step per call and reaches kOne from kLowest.
    std::uint32_t rate = kLowest;
    int calls = 0;
    while (rate < kOne) {
        const std::uint32_t next = RateAfter(33'400'000, kTarget, rate, true);
        assert(next > rate);
        assert(next - rate <= kStep);
        rate = next;
        ++calls;
    }
    assert(rate == kOne);
    // 55706 + 15 * 655 = 65531, so the last call fills the rest: 16 calls.
    assert(calls == 16);
    // A rate off the kLowest grid steps by exactly kStep, also near kOne.
    const std::uint32_t grid_off = RateFor(34'000'000, kTarget);
    assert(RateAfter(33'400'000, kTarget, grid_off, true) == grid_off + kStep);
    assert(grid_off + kStep < kOne);
    std::puts("Guest clock: recovery on raises one step and reaches kOne PASS");

    // A late period lowers the rate as RateFor does: 40 ms at rate 1 reads late.
    assert(RateAfter(40'000'000, kTarget, kOne, true) == RateFor(40'000'000, kTarget));
    assert(RateAfter(40'000'000, kTarget, kOne, true) < kOne);
    // kOne with an on-time period stays kOne.
    assert(RateAfter(kTarget, kTarget, kOne, true) == kOne);
    assert(RateAfter(33'400'000, kTarget, kOne, true) == kOne);
    std::puts("Guest clock: late lowers and kOne holds PASS");

    // The 0.3 % band boundary: guest == target * 1003 / 1000 is on time, one ns above is late.
    const std::uint64_t boundary = kTarget * 1003 / 1000;
    // At rate 1 guest == period: the boundary stays kOne and one ns later lowers it.
    assert(RateAfter(boundary, kTarget, kOne, true) == kOne);
    assert(RateAfter(boundary + 1, kTarget, kOne, true) == RateFor(boundary + 1, kTarget));
    assert(RateAfter(boundary + 1, kTarget, kOne, true) < kOne);
    // From kLowest the boundary guest period raises one step; one guest ns above lowers it.
    const std::uint64_t at_edge = PeriodForGuest(boundary, kLowest);
    const std::uint64_t over_edge = PeriodForGuest(boundary + 1, kLowest);
    assert(((at_edge * kLowest) >> 16) == boundary);
    assert(((over_edge * kLowest) >> 16) == boundary + 1);
    assert(RateAfter(at_edge, kTarget, kLowest, true) == kLowest + kStep);
    assert(RateAfter(over_edge, kTarget, kLowest, true) == RateFor(over_edge, kTarget));
    std::puts("Guest clock: 0.3% band boundary PASS");

    // ReadSwitches: EDEN_GUEST_CLOCK_RECOVER and EDEN_GUEST_CLOCK_LOG take the common Truthy
    // spellings; EDEN_GUEST_CLOCK unset or empty keeps enabled_when_unset, "0" and "off" turn
    // the counter off, any other value turns it on.
    const auto set_env = [](const char* name, const char* value) {
        if (value != nullptr) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
    };
    for (const char* const on : {"1", "true", "yes", "on"}) {
        set_env("EDEN_GUEST_CLOCK_RECOVER", on);
        set_env("EDEN_GUEST_CLOCK_LOG", on);
        Eden::GuestClock::ReadSwitches();
        assert(Eden::GuestClock::recover.load());
        assert(Eden::GuestClock::log_changes.load());
    }
    for (const char* const off : {static_cast<const char*>(nullptr), "", "0"}) {
        set_env("EDEN_GUEST_CLOCK_RECOVER", off);
        set_env("EDEN_GUEST_CLOCK_LOG", off);
        Eden::GuestClock::ReadSwitches();
        assert(!Eden::GuestClock::recover.load());
        assert(!Eden::GuestClock::log_changes.load());
    }
    set_env("EDEN_GUEST_CLOCK", nullptr);
    Eden::GuestClock::ReadSwitches(false);
    assert(!Eden::GuestClock::enabled.load());
    Eden::GuestClock::ReadSwitches(true);
    assert(Eden::GuestClock::enabled.load());
    set_env("EDEN_GUEST_CLOCK", "");
    Eden::GuestClock::ReadSwitches(false);
    assert(!Eden::GuestClock::enabled.load());
    for (const char* const off : {"0", "off"}) {
        set_env("EDEN_GUEST_CLOCK", off);
        Eden::GuestClock::ReadSwitches(true);
        assert(!Eden::GuestClock::enabled.load());
    }
    for (const char* const on : {"1", "true", "on"}) {
        set_env("EDEN_GUEST_CLOCK", on);
        Eden::GuestClock::ReadSwitches(false);
        assert(Eden::GuestClock::enabled.load());
    }
    set_env("EDEN_GUEST_CLOCK", nullptr);
    set_env("EDEN_GUEST_CLOCK_RECOVER", nullptr);
    set_env("EDEN_GUEST_CLOCK_LOG", nullptr);
    std::puts("Guest clock: ReadSwitches PASS");

    return 0;
}
