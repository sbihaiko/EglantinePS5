// SPDX-License-Identifier: GPL-3.0-or-later
// Frame intervals (frame_intervals.h, EDEN_FRAME_HIST; issue #262). Each expected value is
// worked out by hand from the nearest-rank definition, not read from the code under test.
#include "frame_intervals.h"

#include <cassert>

int main() {
    using namespace Eden::FrameIntervals;

    // The switch is off unless set to a value other than empty or "0".
    assert(!SwitchEnabled(nullptr));
    assert(!SwitchEnabled(""));
    assert(!SwitchEnabled("0"));
    assert(SwitchEnabled("1"));

    // No intervals: every value is zero.
    const Summary none = Summarize({});
    assert(none.frames == 0);
    assert(none.over50 == 0);
    assert(none.p50_ms == 0.0);
    assert(none.p99_ms == 0.0);
    assert(none.max_ms == 0.0);

    // 98 frames at 16 ms, one at 60 ms, one at 80 ms. Rank 50 of 100 is 16 ms; rank 99 is 60 ms.
    std::vector<double> mostly_fast(98, 16.0);
    mostly_fast.push_back(60.0);
    mostly_fast.push_back(80.0);
    const Summary fast = Summarize(mostly_fast);
    assert(fast.frames == 100);
    assert(fast.over50 == 2);
    assert(fast.p50_ms == 16.0);
    assert(fast.p99_ms == 60.0);
    assert(fast.max_ms == 80.0);

    // Input order does not matter. Sorted 10, 20, 90: rank 2 is 20 ms, rank 3 is 90 ms.
    const Summary unsorted = Summarize({90.0, 10.0, 20.0});
    assert(unsorted.frames == 3);
    assert(unsorted.over50 == 1);
    assert(unsorted.p50_ms == 20.0);
    assert(unsorted.p99_ms == 90.0);
    assert(unsorted.max_ms == 90.0);

    // Over 50 ms is strict: a frame of exactly 50 ms does not count.
    const Summary edge = Summarize({50.0});
    assert(edge.over50 == 0);
    assert(edge.p99_ms == 50.0);

    return 0;
}
