// SPDX-License-Identifier: GPL-3.0-or-later
// Staging buffers of Eden's pool on the console (tools/prepare-vulkan-port.py, vulkan_staging_buffer_pool.cpp).
//
// Eden makes a staging buffer the next power of two above its transfer: 512 MiB for a transfer of
// 341 MiB. On the console a buffer that size is one block of the pool the CPU shares with the GPU,
// so 171 MiB were asked for and never used, and the request fails where the pool's largest free
// block is smaller (a Switch 2 title was refused 512 MiB with 480 MiB free). Above 16 MiB a buffer
// is now its transfer rounded up to 16 MiB, whichever side writes it: the GPU's own output of a
// 213 MiB BC texture asked for 256 MiB (Ocarina of Time). Up to 16 MiB it stays Eden's power of
// two.
//
// Eden keeps a buffer the GPU is done with for the next transfer of the same power of two. Above
// 16 MiB it can be smaller than that transfer, so a kept buffer is handed out only when its own
// size holds the transfer, and one too small for a new transfer is let go before the new one is
// made.
//
// When the console refuses a buffer, every kept one the GPU is done with is let go and the buffer
// is asked for once more.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace Eden::StagingBuffers {
inline constexpr std::uint64_t kExactAbove = std::uint64_t{16} << 20;
inline constexpr std::uint64_t kStep = std::uint64_t{16} << 20;

// Whether a transfer of `size` bytes gets a buffer of its own size. `mapped` says the CPU writes
// or reads it (Eden's Upload and Download kinds); a buffer only the GPU uses is exact too.
constexpr bool Exact(std::uint64_t size, bool mapped) noexcept {
    (void)mapped;
    return size > kExactAbove;
}

// The size of the buffer made for `size` bytes; `log2` is Eden's Log2Ceil of it.
constexpr std::uint64_t Size(std::uint64_t size, unsigned log2, bool exact) noexcept {
    return exact ? (size + kStep - 1) / kStep * kStep : std::uint64_t{1} << log2;
}

// What a kept buffer holds: the size it was made with, or Eden's power of two where a caller has
// none (an exact buffer is bigger than its own bucket's power of two for small steps, and smaller
// above).
constexpr std::uint64_t Holds(std::uint64_t made_bytes, unsigned log2) noexcept {
    return made_bytes != 0 ? made_bytes : std::uint64_t{1} << log2;
}

// What a pool entry holds. The pool records the size it made; a caller without one (the test
// fixtures) falls back to the mapping, then the power of two.
template <class Entry>
constexpr std::uint64_t Holds(const Entry& entry) noexcept {
    if constexpr (requires { entry.size; }) {
        return Holds(entry.size, entry.log2_level);
    } else {
        return Holds(entry.mapped_span.size(), entry.log2_level);
    }
}

// EDEN_STAGING_KEEP_FRAMES: whether the keep cap may let go of a kept buffer when the pool's frame
// `frame` ends. `last_use` is the frame that last handed the buffer out, or took it back from a
// deferred use; a buffer used in the frame that ends has gone 0 frames unused. The cap lets go
// only of a buffer that `keep_frames` frames left unused, so 0 is the cap with no age rule.
constexpr bool IdleLongEnough(std::uint64_t frame, std::uint64_t last_use,
                              std::uint64_t keep_frames) noexcept {
    return frame - (std::min)(frame, last_use) >= keep_frames;
}

struct Released {
    std::size_t buffers = 0;
    std::uint64_t bytes = 0;
    Released& operator+=(const Released& other) noexcept {
        buffers += other.buffers;
        bytes += other.bytes;
        return *this;
    }
};

// Lets go of the kept buffers of one level that `drop` picks. `level` is the pool's
// StagingBuffers: its entries and the two places in them where its next search and its next
// release start, which stay inside the list.
template <class Level, class Drop>
Released ReleaseFrom(Level& level, Drop&& drop) {
    Released released;
    auto& entries = level.entries;
    const auto kept = std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
        if (!drop(entry)) return false;
        ++released.buffers;
        released.bytes += Holds(entry);
        return true;
    });
    entries.erase(kept, entries.end());
    if (level.delete_index >= entries.size()) level.delete_index = 0;
    if (level.iterate_index > entries.size()) level.iterate_index = 0;
    return released;
}
} // namespace Eden::StagingBuffers
