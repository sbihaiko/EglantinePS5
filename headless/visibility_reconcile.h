// SPDX-License-Identifier: GPL-3.0-or-later
// Reconcile timer, retry bounds and conflict report for apply-once (spec #195, issue #214).
#pragma once

#include "visibility_apply.h"
#include "visibility_matrix.h"
#include "visibility_plan.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::VisibilityReconcile {

inline constexpr std::int64_t kTickPeriodMs = 60000;
inline constexpr std::int64_t kRestoreDeadlineMs = 0;

class Ledger {
public:
    std::vector<VisibilityApply::ConflictRow> Conflicts() const { return {}; }
};

inline std::int64_t NextTickMs(std::int64_t) { return 0; }

inline VisibilityApply::OnceReport ReconcileTick(VisibilityApply::Store&, std::string_view,
                                                 const VisibilityMatrix::Matrix*,
                                                 const VisibilityPlan::Mapping&,
                                                 const std::vector<std::string>&, const std::string&,
                                                 const std::string&, bool, bool, Ledger&, std::int64_t) {
    return {};
}

} // namespace Eden::VisibilityReconcile
