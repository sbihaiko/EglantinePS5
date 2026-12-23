// SPDX-License-Identifier: GPL-3.0-or-later
// Presentation intervals of one report window (EDEN_FRAME_HIST; issue #262). The switch is read
// once at start and is off by default.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Eden::FrameIntervals {

inline bool SwitchEnabled(const char* value) {
    return value != nullptr && *value != '\0' && std::strcmp(value, "0") != 0;
}

inline bool Enabled() {
    static const bool on = SwitchEnabled(std::getenv("EDEN_FRAME_HIST"));
    return on;
}

struct Summary {
    unsigned frames{};
    unsigned over50{};
    double p50_ms{};
    double p99_ms{};
    double max_ms{};
};

// Nearest rank: the value at rank ceil(p * n), counted from 1 in sorted order.
inline double NearestRank(const std::vector<double>& sorted, unsigned percent) {
    const std::size_t n = sorted.size();
    const std::size_t rank = (n * percent + 99) / 100;
    return sorted[rank - 1];
}

inline Summary Summarize(std::vector<double> intervals_ms) {
    Summary summary;
    summary.frames = static_cast<unsigned>(intervals_ms.size());
    if (intervals_ms.empty()) return summary;
    std::sort(intervals_ms.begin(), intervals_ms.end());
    for (const double ms : intervals_ms) summary.over50 += ms > 50.0;
    summary.p50_ms = NearestRank(intervals_ms, 50);
    summary.p99_ms = NearestRank(intervals_ms, 99);
    summary.max_ms = intervals_ms.back();
    return summary;
}

}  // namespace Eden::FrameIntervals
