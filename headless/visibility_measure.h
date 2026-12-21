// SPDX-License-Identifier: GPL-3.0-or-later
// Measurement of the app.db writers and of the registration reset of visible (spec #195, issue #237,
// Spike 5). Pure logic: the SQLite and stat work sits in the tile filter adapter, so the host check
// runs without a console.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityMeasure {

inline constexpr const char* kSwitch = "EDEN_VISIBILITY_MEASURE";
inline constexpr const char* kCaseSwitch = "EDEN_VISIBILITY_MEASURE_CASE";
inline constexpr long long kWindowMs = 60000;
inline constexpr long long kIntervalMs = 250;
inline constexpr int kLockProbeEvery = 4;
inline constexpr int kCodeOk = 0;
inline constexpr int kCodeBusy = 5;
inline constexpr int kCodeLocked = 6;

struct Reading {
    int code = -1;
    int visible = -1;
};

struct Totals {
    int reads = 0;
    int read_ok = 0;
    int read_busy = 0;
    int read_locked = 0;
    int read_other = 0;
    int changes = 0;
    int resets_to_visible = 0;
    int lock_probes = 0;
    int lock_ok = 0;
    int lock_busy = 0;
    int lock_locked = 0;
    int lock_other = 0;
    int writer_changes = 0;
};

inline bool ValidCaseLabel(std::string_view) { return false; }

class Tally {
public:
    std::vector<std::string> OnRead(long long, Reading) { return {}; }
    std::vector<std::string> OnLock(long long, int) { return {}; }
    std::vector<std::string> OnStamp(long long, const std::string&) { return {}; }
    std::string Summary(long long) const { return {}; }
    const Totals& totals() const { return totals_; }

private:
    Totals totals_;
};

} // namespace Eden::VisibilityMeasure
