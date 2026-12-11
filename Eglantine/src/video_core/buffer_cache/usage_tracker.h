// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <span>
#include <utility>
#include <vector>

#include "common/alignment.h"
#include "common/common_types.h"
#include "common/logging.h"
#include "video_core/nx2_backx.h"
#include "video_core/nx2_perf.h"
#include "video_core/nx2_port_switches.h"

namespace VideoCommon {

class UsageTracker {
    // PAGE_SHIFT is a macro on FreeBSD
    static constexpr size_t BUFFER_BYTES_PER_BITSHIFT = 6;
    static constexpr size_t BUFFER_PAGE_SHIFT = 6 + BUFFER_BYTES_PER_BITSHIFT;
    static constexpr size_t BUFFER_PAGE_BYTES = 1 << BUFFER_PAGE_SHIFT;
    static constexpr size_t BLOCK_WORDS_SHIFT = 6; // 64 u64 words (256 KiB) per dirty_blocks bit
    static constexpr size_t BLOCK_WORDS = size_t{1} << BLOCK_WORDS_SHIFT;
    static constexpr size_t RECENT_SLOTS = 8;

public:
    UsageTracker() = default;

    explicit UsageTracker(size_t size) {
        EnsureSize(size);
    }

    void EnsureSize(size_t size) {
        const size_t num_pages = (size >> BUFFER_PAGE_SHIFT) + 1;
        if (pages.size() < num_pages) {
            pages.resize(num_pages, 0ULL);
            const size_t num_blocks = (num_pages + BLOCK_WORDS - 1) >> BLOCK_WORDS_SHIFT;
            const size_t num_block_words = (num_blocks + 63) >> 6;
            if (dirty_blocks.size() < num_block_words) {
                dirty_blocks.resize(num_block_words, 0ULL);
            }
        }
    }

    [[nodiscard]] bool IsTracked() const noexcept {
        return tracked;
    }

    void Reset() noexcept {
        if (!tracked) {
            return;
        }
        tracked = false;
        if (VideoCore::PortSwitches::PerfCaches()) {
            // EDEN_NX2_PORT_PERF_CACHES (#57): clear only 64-word blocks actually written.
            const size_t num_pages = pages.size();
            for (size_t bw = dirty_word_begin; bw < dirty_word_end; ++bw) {
                u64 bits = dirty_blocks[bw];
                if (bits == 0) {
                    continue;
                }
                dirty_blocks[bw] = 0;
                while (bits != 0) {
                    const size_t bit = static_cast<size_t>(std::countr_zero(bits));
                    bits &= bits - 1;
                    const size_t block = (bw << 6) | bit;
                    const size_t start = block << BLOCK_WORDS_SHIFT;
                    const size_t end = (std::min)(start + BLOCK_WORDS, num_pages);
                    std::fill(pages.begin() + static_cast<std::ptrdiff_t>(start),
                              pages.begin() + static_cast<std::ptrdiff_t>(end), 0ULL);
                }
            }
            if (BackX::g_verify && std::ranges::any_of(pages, [](u64 word) { return word != 0; })) {
                BackX::Mismatch("usage tracker word set outside the tracked extent",
                                dirty_word_begin, dirty_word_end);
                std::ranges::fill(pages, 0ULL);
                std::ranges::fill(dirty_blocks, 0ULL);
            }
            dirty_word_begin = 0;
            dirty_word_end = 0;
        } else {
            // EDEN_NX2_PORT_PERF_CACHES unset: the base writes lie in [set_begin, set_end).
            std::fill(pages.begin() + static_cast<std::ptrdiff_t>(set_begin),
                      pages.begin() + static_cast<std::ptrdiff_t>(set_end), 0ULL);
            if (BackX::g_verify && std::ranges::any_of(pages, [](u64 word) { return word != 0; })) {
                BackX::Mismatch("usage tracker word set outside the tracked extent", set_begin,
                                set_end);
                std::ranges::fill(pages, 0ULL);
            }
            set_begin = 0;
            set_end = 0;
        }
        recent.fill({~u64{0}, 0});
        full_begin = 0;
        full_end = 0;
        full2_begin = 0;
        full2_end = 0;
    }

    void Track(u64 offset, u64 size) noexcept {
        // Tracking is idempotent until Reset: skip ranges tracked just before. Draws bind the
        // same (often multi-megabyte) storage buffers again and again, and each Track wrote a
        // word per 4 KiB of the range.
        // EDEN_NX2_PORT_FRAMEPACING (#46) widens the recent list from four to eight ranges.
        // EDEN_NX2_PORT_PERF_CACHES (#57) uses all eight slots.
        const bool perf_caches = VideoCore::PortSwitches::PerfCaches();
        const bool frame_pacing = VideoCore::PortSwitches::FramePacing();
        const size_t recent_count =
            perf_caches ? RECENT_SLOTS : (frame_pacing ? recent.size() : 4);
        for (size_t i = 0; i < recent_count; ++i) {
            const auto& [recent_offset, recent_size] = recent[i];
            if (recent_offset == offset && recent_size == size) {
                return;
            }
        }
        tracked = true;
        recent[recent_cursor++ % recent_count] = {offset, size};
        const size_t page = offset >> BUFFER_PAGE_SHIFT;
        const size_t page_end = (offset + size) >> BUFFER_PAGE_SHIFT;
        if (page_end < page || page_end >= pages.size()) {
            return;
        }
        if (!perf_caches) {
            // EDEN_NX2_PORT_PERF_CACHES unset: TrackPage and FillPages below set words only in
            // [page, page_end].
            set_begin = set_end == 0 ? page : (std::min)(set_begin, page);
            set_end = (std::max)(set_end, page_end + 1);
        }
        TrackPage(page, offset, size);
        if (page == page_end) {
            return;
        }
        FillPages(page + 1, page_end);
        const size_t offset_end = offset + size;
        const size_t offset_end_page_aligned = Common::AlignDown(offset_end, BUFFER_PAGE_BYTES);
        TrackPage(page_end, offset_end_page_aligned, offset_end - offset_end_page_aligned);
    }

    [[nodiscard]] bool IsUsed(u64 offset, u64 size) const noexcept {
        if (VideoCore::PortSwitches::PerfCaches() && (!tracked || size == 0)) {
            return false;
        }
        const size_t page = offset >> BUFFER_PAGE_SHIFT;
        const size_t page_end = (offset + size) >> BUFFER_PAGE_SHIFT;
        if (page_end < page || page_end >= pages.size()) {
            return false;
        }
        const size_t last_page = (offset + size - 1) >> BUFFER_PAGE_SHIFT;
        if (VideoCore::PortSwitches::PerfCaches() && full_begin < full_end &&
            page < full_end && last_page >= full_begin) {
            return true;
        }
        if (IsPageUsed(page, offset, size)) {
            return true;
        }
        for (size_t i = page + 1; i < page_end; i++) {
            if (pages[i] != 0) {
                return true;
            }
        }
        const size_t offset_end = offset + size;
        const size_t offset_end_page_aligned = Common::AlignDown(offset_end, BUFFER_PAGE_BYTES);
        return IsPageUsed(page_end, offset_end_page_aligned, offset_end - offset_end_page_aligned);
    }

    [[nodiscard]] std::span<const u64> Pages() const noexcept {
        if (VideoCore::PortSwitches::PerfCaches() && full_begin < full_end) {
            MaterializeRange(full_begin, full_end);
        }
        return pages;
    }

private:
    void MarkBlockDirty(size_t word_index) const noexcept {
        const size_t block = word_index >> BLOCK_WORDS_SHIFT;
        const size_t bw = block >> 6;
        dirty_blocks[bw] |= u64{1} << (block & 63);
        dirty_word_begin = dirty_word_end == 0 ? bw : (std::min)(dirty_word_begin, bw);
        dirty_word_end = (std::max)(dirty_word_end, bw + 1);
    }

    void MaterializeRange(size_t begin, size_t end) const noexcept {
        if (begin >= end) {
            return;
        }
        std::fill(pages.begin() + static_cast<std::ptrdiff_t>(begin),
                  pages.begin() + static_cast<std::ptrdiff_t>(end), ~u64{0});
        const size_t first_block = begin >> BLOCK_WORDS_SHIFT;
        const size_t last_block = (end - 1) >> BLOCK_WORDS_SHIFT;
        for (size_t block = first_block; block <= last_block; ++block) {
            const size_t bw = block >> 6;
            dirty_blocks[bw] |= u64{1} << (block & 63);
            dirty_word_begin = dirty_word_end == 0 ? bw : (std::min)(dirty_word_begin, bw);
            dirty_word_end = (std::max)(dirty_word_end, bw + 1);
        }
    }

    void FillPages(size_t begin, size_t end) noexcept {
        if (begin >= end) {
            return;
        }
        if (VideoCore::PortSwitches::PerfCaches()) {
            // EDEN_NX2_PORT_PERF_CACHES (#57): keep the widest contiguous all-ones run
            // [full_begin, full_end) implicit without touching pages[] or Reset(). Disjoint
            // smaller runs materialize into pages[].
            if (full_end == 0) {
                full_begin = begin;
                full_end = end;
                return;
            }
            if (end < full_begin || begin > full_end) {
                if (end - begin > full_end - full_begin) {
                    MaterializeRange(full_begin, full_end);
                    full_begin = begin;
                    full_end = end;
                } else {
                    MaterializeRange(begin, end);
                }
                return;
            }
            full_begin = (std::min)(begin, full_begin);
            full_end = (std::max)(end, full_end);
            return;
        }
        // EDEN_NX2_PORT_PERF_CACHES unset: the base fill.
        // EDEN_NX2_PORT_FRAMEPACING unset: the original single-run fill.
        if (!VideoCore::PortSwitches::FramePacing()) {
            if (end < full_begin || begin > full_end) {
                std::fill(pages.begin() + begin, pages.begin() + end, ~u64{0});
                if (end - begin > full_end - full_begin) {
                    full_begin = begin;
                    full_end = end;
                }
                return;
            }
            if (Nx2Perf::Verify()) {
                static std::atomic<u32> logged{};
                const size_t check_begin = (std::max)(begin, full_begin);
                const size_t check_end = (std::min)(end, full_end);
                if (!std::all_of(pages.begin() + check_begin, pages.begin() + check_end,
                                 [](u64 page) { return page == ~u64{0}; }) &&
                    logged.fetch_add(1, std::memory_order_relaxed) < 64) {
                    LOG_ERROR(HW_GPU, "Nx2Perf draw-binds: usage pages {}..{} not all tracked",
                              check_begin, check_end);
                }
                std::fill(pages.begin() + begin, pages.begin() + end, ~u64{0});
            } else {
                if (begin < full_begin) {
                    std::fill(pages.begin() + begin, pages.begin() + full_begin, ~u64{0});
                }
                if (end > full_end) {
                    std::fill(pages.begin() + full_end, pages.begin() + end, ~u64{0});
                }
            }
            full_begin = (std::min)(begin, full_begin);
            full_end = (std::max)(end, full_end);
            return;
        }
        // Pages in [full_begin, full_end) and [full2_begin, full2_end) are all ones already
        // (only Reset clears a page): fill around those runs and grow them, so a multi-region
        // multi-megabyte binding stays O(1) once filled (EDEN_NX2_PORT_FRAMEPACING, #46).
        const auto fill_against = [&](size_t& fb, size_t& fe) -> bool {
            if (fe == 0) {
                std::fill(pages.begin() + begin, pages.begin() + end, ~u64{0});
                fb = begin;
                fe = end;
                return true;
            }
            if (end < fb || begin > fe) {
                return false;
            }
            if (Nx2Perf::Verify()) {
                static std::atomic<u32> logged{};
                const size_t check_begin = (std::max)(begin, fb);
                const size_t check_end = (std::min)(end, fe);
                if (!std::all_of(pages.begin() + check_begin, pages.begin() + check_end,
                                 [](u64 page) { return page == ~u64{0}; }) &&
                    logged.fetch_add(1, std::memory_order_relaxed) < 64) {
                    LOG_ERROR(HW_GPU, "Nx2Perf draw-binds: usage pages {}..{} not all tracked",
                              check_begin, check_end);
                }
                std::fill(pages.begin() + begin, pages.begin() + end, ~u64{0});
            } else {
                if (begin < fb) {
                    std::fill(pages.begin() + begin, pages.begin() + fb, ~u64{0});
                }
                if (end > fe) {
                    std::fill(pages.begin() + fe, pages.begin() + end, ~u64{0});
                }
            }
            fb = (std::min)(begin, fb);
            fe = (std::max)(end, fe);
            return true;
        };
        if (fill_against(full_begin, full_end)) {
            return;
        }
        if (fill_against(full2_begin, full2_end)) {
            return;
        }
        std::fill(pages.begin() + begin, pages.begin() + end, ~u64{0});
        if (end - begin > full2_end - full2_begin) {
            full2_begin = begin;
            full2_end = end;
            if (full2_end - full2_begin > full_end - full_begin) {
                std::swap(full_begin, full2_begin);
                std::swap(full_end, full2_end);
            }
        }
    }

    void TrackPage(u64 page, u64 offset, u64 size) noexcept {
        if (size == 0) {
            return;
        }
        if (VideoCore::PortSwitches::PerfCaches()) {
            if (page >= full_begin && page < full_end) {
                return;
            }
            const size_t offset_in_page = offset % BUFFER_PAGE_BYTES;
            const size_t first_bit = offset_in_page >> BUFFER_BYTES_PER_BITSHIFT;
            const size_t bytes = std::min<size_t>(size, BUFFER_PAGE_BYTES - offset_in_page);
            const size_t last_bit = (offset_in_page + bytes - 1) >> BUFFER_BYTES_PER_BITSHIFT;
            const size_t num_bits = last_bit - first_bit + 1;
            const size_t mask = ~u64{0} >> (64 - num_bits);
            const u64 bits = (~u64{0} & mask) << first_bit;
            if ((pages[page] & bits) != bits) {
                pages[page] |= bits;
                MarkBlockDirty(static_cast<size_t>(page));
            }
            return;
        }
        // EDEN_NX2_PORT_PERF_CACHES unset: the base page write.
        const size_t offset_in_page = offset % BUFFER_PAGE_BYTES;
        const size_t first_bit = offset_in_page >> BUFFER_BYTES_PER_BITSHIFT;
        const size_t bytes = std::min<size_t>(size, BUFFER_PAGE_BYTES - offset_in_page);
        const size_t last_bit = (offset_in_page + bytes - 1) >> BUFFER_BYTES_PER_BITSHIFT;
        const size_t num_bits = last_bit - first_bit + 1;
        const size_t mask = ~u64{0} >> (64 - num_bits);
        pages[page] |= (~u64{0} & mask) << first_bit;
    }

    bool IsPageUsed(u64 page, u64 offset, u64 size) const noexcept {
        if (size == 0) {
            return false;
        }
        const size_t offset_in_page = offset % BUFFER_PAGE_BYTES;
        const size_t first_bit = offset_in_page >> BUFFER_BYTES_PER_BITSHIFT;
        const size_t bytes = std::min<size_t>(size, BUFFER_PAGE_BYTES - offset_in_page);
        const size_t last_bit = (offset_in_page + bytes - 1) >> BUFFER_BYTES_PER_BITSHIFT;
        const size_t num_bits = last_bit - first_bit + 1;
        const size_t mask = ~u64{0} >> (64 - num_bits);
        const size_t mask2 = (~u64{0} & mask) << first_bit;
        return (pages[page] & mask2) != 0;
    }

private:
    mutable std::vector<u64> pages;
    mutable std::vector<u64> dirty_blocks;
    mutable size_t dirty_word_begin{};
    mutable size_t dirty_word_end{};
    /// Ranges tracked last, (offset, size).
    std::array<std::pair<u64, u64>, RECENT_SLOTS> recent{{
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
        {~u64{0}, 0},
    }};
    size_t recent_cursor{};
    /// Implicit all-ones page run [full_begin, full_end); zero writes on Track and Reset.
    size_t full_begin{};
    size_t full_end{};
    /// EDEN_NX2_PORT_FRAMEPACING (#46): the second all-ones run of the base fill.
    size_t full2_begin{};
    size_t full2_end{};
    /// EDEN_NX2_PORT_PERF_CACHES unset: the words set since the last reset lie in
    /// [set_begin, set_end) (none when set_end is 0).
    size_t set_begin{};
    size_t set_end{};
    bool tracked{};
};

} // namespace VideoCommon
