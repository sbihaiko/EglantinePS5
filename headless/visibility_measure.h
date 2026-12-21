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
inline constexpr const char* kDelaySwitch = "EDEN_VISIBILITY_MEASURE_DELAY_S";
inline constexpr const char* kDetachSwitch = "EDEN_VISIBILITY_MEASURE_DETACH";
inline constexpr int kMaxDelayS = 600;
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

inline bool ValidCaseLabel(std::string_view label) {
    if (label.empty() || label.size() > 32) return false;
    for (char c : label) {
        const bool allowed = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
        if (!allowed) return false;
    }
    return true;
}

// An empty value is no delay. Otherwise the value holds only decimal digits and stays at most kMaxDelayS.
inline bool ParseDelaySeconds(std::string_view value, int& seconds) {
    seconds = 0;
    long long total = 0;
    for (char c : value) {
        if (c < '0' || c > '9') return false;
        total = total * 10 + (c - '0');
        if (total > kMaxDelayS) return false;
    }
    seconds = static_cast<int>(total);
    return true;
}

class Tally {
public:
    std::vector<std::string> OnRead(long long at_ms, Reading reading) {
        ++totals_.reads;
        if (reading.code != kCodeOk) {
            CountFailedRead(reading.code);
            return {Head(at_ms, "read_code") + " code=" + std::to_string(reading.code)};
        }
        if (reading.visible != 0 && reading.visible != 1) {
            ++totals_.read_other;
            return {Head(at_ms, "read_code") + " code=0 visible=none"};
        }
        ++totals_.read_ok;
        std::vector<std::string> lines;
        if (last_visible_ != -1 && reading.visible != last_visible_) {
            ++totals_.changes;
            if (reading.visible == 1) ++totals_.resets_to_visible;
            lines.push_back(Head(at_ms, "change") + " from=" + std::to_string(last_visible_) +
                            " to=" + std::to_string(reading.visible));
        }
        last_visible_ = reading.visible;
        return lines;
    }

    std::vector<std::string> OnLock(long long at_ms, int code) {
        ++totals_.lock_probes;
        if (code == kCodeOk) ++totals_.lock_ok;
        else if (code == kCodeBusy) ++totals_.lock_busy;
        else if (code == kCodeLocked) ++totals_.lock_locked;
        else ++totals_.lock_other;
        return {Head(at_ms, "lock") + " code=" + std::to_string(code)};
    }

    std::vector<std::string> OnStamp(long long at_ms, const std::string& stamp) {
        if (stamped_ && stamp == last_stamp_) return {};
        stamped_ = true;
        last_stamp_ = stamp;
        ++totals_.writer_changes;
        return {Head(at_ms, "writer") + " stamp=" + stamp};
    }

    std::string Summary(long long at_ms) const {
        const Totals& t = totals_;
        return Head(at_ms, "summary") + " reads=" + std::to_string(t.reads) +
               " read_ok=" + std::to_string(t.read_ok) +
               " read_busy=" + std::to_string(t.read_busy) +
               " read_locked=" + std::to_string(t.read_locked) +
               " read_other=" + std::to_string(t.read_other) +
               " changes=" + std::to_string(t.changes) +
               " resets_to_visible=" + std::to_string(t.resets_to_visible) +
               " lock_probes=" + std::to_string(t.lock_probes) +
               " lock_ok=" + std::to_string(t.lock_ok) +
               " lock_busy=" + std::to_string(t.lock_busy) +
               " lock_locked=" + std::to_string(t.lock_locked) +
               " lock_other=" + std::to_string(t.lock_other) +
               " writer_changes=" + std::to_string(t.writer_changes);
    }

    const Totals& totals() const { return totals_; }

private:
    static std::string Head(long long at_ms, const char* kind) {
        return std::string("TILE_FILTER measure ") + kind + " at_ms=" + std::to_string(at_ms);
    }

    void CountFailedRead(int code) {
        if (code == kCodeBusy) ++totals_.read_busy;
        else if (code == kCodeLocked) ++totals_.read_locked;
        else ++totals_.read_other;
    }

    Totals totals_;
    int last_visible_ = -1;
    bool stamped_ = false;
    std::string last_stamp_;
};

} // namespace Eden::VisibilityMeasure
