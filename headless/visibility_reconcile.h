// SPDX-License-Identifier: GPL-3.0-or-later
// Reconcile timer, retry bounds and conflict report for apply-once (spec #195, issue #214). The
// timer runs apply-once once per period. A row that a writer resets three times in a row is held,
// and after three holds it becomes a persistent conflict that the filter stops writing.
#pragma once

#include "visibility_apply.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityReconcile {

namespace VA = Eden::VisibilityApply;
namespace VM = Eden::VisibilityMatrix;
namespace VP = Eden::VisibilityPlan;

inline constexpr std::int64_t kTickPeriodMs = 60000;
inline constexpr std::int64_t kRestoreDeadlineMs = kTickPeriodMs + VA::kLockTimeoutMs;
inline constexpr int kFightWrites = 3;
inline constexpr int kMaxStrikes = 3;
inline constexpr std::int64_t kHoldBaseMs = 300000;
inline constexpr std::int64_t kHoldCapMs = 900000;

inline std::int64_t NextTickMs(std::int64_t now_ms) { return now_ms + kTickPeriodMs; }

inline std::int64_t HoldMs(int strikes) {
    std::int64_t hold = kHoldBaseMs;
    for (int i = 1; i < strikes && hold < kHoldCapMs; ++i) hold *= 2;
    return std::min(hold, kHoldCapMs);
}

class Ledger final : public VA::Gate {
public:
    void SetNow(std::int64_t now_ms) { now_ms_ = now_ms; }

    // A new matrix revision ends every hold and clears the strikes (issue #241).
    void Activated(std::uint64_t revision) override {
        if (has_revision_ && revision != revision_) rows_.clear();
        revision_ = revision;
        has_revision_ = true;
    }

    std::vector<VA::Desired> Admit(const std::vector<VA::Desired>& desired) override {
        std::vector<VA::Desired> admitted;
        for (const VA::Desired& want : desired) {
            const Row* row = Find(want.suffix, want.title_id);
            if (row != nullptr && (row->persistent || now_ms_ < row->hold_until_ms)) continue;
            admitted.push_back(want);
        }
        return admitted;
    }

    void Record(const VA::BatchReport& report) override {
        if (report.result != VA::Result::ok) return;
        for (Row& row : rows_) {
            const bool written = std::any_of(report.changes.begin(), report.changes.end(),
                                             [&row](const VA::Change& change) {
                                                 return change.suffix == row.suffix &&
                                                        change.title_id == row.title_id;
                                             });
            if (!written) row.consecutive_writes = 0;
        }
        for (const VA::Change& change : report.changes) {
            Row& row = FindOrAdd(change.suffix, change.title_id);
            if (++row.consecutive_writes < kFightWrites) continue;
            row.consecutive_writes = 0;
            ++row.strikes;
            row.hold_until_ms = now_ms_ + HoldMs(row.strikes);
            row.persistent = row.strikes >= kMaxStrikes;
        }
    }

    std::vector<VA::ConflictRow> Conflicts() const {
        std::vector<VA::ConflictRow> conflicts;
        for (const Row& row : rows_)
            if (row.persistent)
                conflicts.push_back({row.suffix, row.title_id, VA::Conflict::persistent_rewrite});
        return conflicts;
    }

private:
    struct Row {
        std::string suffix;
        std::string title_id;
        int consecutive_writes = 0;
        int strikes = 0;
        std::int64_t hold_until_ms = 0;
        bool persistent = false;
    };

    const Row* Find(const std::string& suffix, const std::string& title_id) const {
        for (const Row& row : rows_)
            if (row.suffix == suffix && row.title_id == title_id) return &row;
        return nullptr;
    }

    Row& FindOrAdd(const std::string& suffix, const std::string& title_id) {
        for (Row& row : rows_)
            if (row.suffix == suffix && row.title_id == title_id) return row;
        rows_.push_back(Row{suffix, title_id});
        return rows_.back();
    }

    std::int64_t now_ms_ = 0;
    std::uint64_t revision_ = 0;
    bool has_revision_ = false;
    std::vector<Row> rows_;
};

inline VA::OnceReport ReconcileTick(VA::Store& store, std::string_view csv, const VM::Matrix* active,
                                    const VP::Mapping& mapping, const std::vector<std::string>& console_users,
                                    const std::string& database, const std::string& operation,
                                    bool apply_enabled, bool reconcile_enabled, Ledger& ledger,
                                    std::int64_t now_ms) {
    if (!reconcile_enabled) {
        VA::OnceReport report;
        report.batch.result = VA::Result::disabled;
        return report;
    }
    ledger.SetNow(now_ms);
    return VA::ApplyOnce(store, csv, active, mapping, console_users, database, operation, apply_enabled,
                         &ledger);
}

} // namespace Eden::VisibilityReconcile
