// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace Eden::CollectorWriteback {

/// #120/#132/#150: the collector's GPU drop write-back queues only an image within the overlap
/// download cap whose guest range is downloadable. Without the cap an oversized BadOverlap image
/// takes a staging buffer and is written back on every drop.
[[nodiscard]] constexpr bool GpuDropWritebackEligible(bool switch_on, bool within_overlap_cap,
                                                      bool downloadable) noexcept {
    return switch_on && within_overlap_cap && downloadable;
}

/// Either the overlap write-back or the GPU drop write-back checks newer data first. The check
/// must run whenever one of them is a candidate, before any write-back is queued.
[[nodiscard]] constexpr bool ChecksNewerData(bool overlap_writeback,
                                             bool drop_candidate) noexcept {
    return overlap_writeback || drop_candidate;
}

/// A drop candidate that newer data covers is not written back; its pages are marked stale as
/// before. A candidate with no newer data over it is queued for a collector write-back.
[[nodiscard]] constexpr bool QueuesGpuDropWriteback(bool drop_candidate, bool covered) noexcept {
    return drop_candidate && !covered;
}

} // namespace Eden::CollectorWriteback
