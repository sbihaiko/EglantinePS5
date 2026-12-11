// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

// EglantinePS5: the guest code ranges of compiled blocks, bucketed by 4 KiB guest page. Upstream
// keeps an interval map of hash sets, whose insertion splits intervals and copies their sets
// wherever a new block overlaps compiled ones (most do), on every block compilation.

#pragma once

#include <vector>

#include <boost/icl/interval_set.hpp>
#include "common/container/unordered_map.h"
#include "common/container/unordered_set.h"

#include "dynarmic/ir/location_descriptor.h"

namespace Dynarmic::Backend {

// EDEN_JIT_PAGE_BUCKETS=1 turns the page buckets on; off by default.
bool EdenJitPageBuckets();

template<typename P>
class BlockRangeInformation {
public:
    explicit BlockRangeInformation(bool page_buckets_on = EdenJitPageBuckets()) : page_buckets{page_buckets_on} {}

    void AddRange(boost::icl::discrete_interval<P> range, IR::LocationDescriptor location);
    void ClearCache();
    ::Common::unordered_set<IR::LocationDescriptor> InvalidateRanges(const boost::icl::interval_set<P>& ranges);

    size_t BucketCount() const { return pages.size(); }
    size_t LargeRangeCount() const { return large_ranges.size(); }
    u64 BucketReads() const { return bucket_reads; }

private:
    struct Entry {
        P first;
        P last;
        IR::LocationDescriptor location;
    };
    static constexpr unsigned page_bits = 12;
    static constexpr u64 MaxPagesPerRange = 64;
    bool page_buckets;
    ::Common::unordered_map<P, std::vector<Entry>> pages;
    std::vector<Entry> large_ranges;
    u64 bucket_reads{};
};

}  // namespace Dynarmic::Backend
