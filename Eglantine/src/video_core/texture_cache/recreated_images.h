// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <unordered_map>

#include "common/common_types.h"

namespace VideoCommon {

/// Frames a re-created image stays out of the aggressive collector (#138). The aggressive age is
/// 10 frames; a window several times longer covers an image made again shortly after it was
/// dropped.
inline constexpr u64 RecreatedWindowFrames = 30;
/// Frames between kept-image counter log lines (#138).
inline constexpr u64 RecreatedLogWindowFrames = 600;

/// The aggressive collector keeps an image made again at the same GPU address, format and size
/// within RecreatedWindowFrames instead of evicting it (#138). Off, the collector behaves as
/// before. EDEN_NX2_TC_KEEP_RECREATED=1 turns it on; read once at start.
namespace RecreatedImageSwitches {

inline std::atomic<bool> g_keep_recreated{false};

inline void ReadSwitch() {
    const char* const value = std::getenv("EDEN_NX2_TC_KEEP_RECREATED");
    g_keep_recreated.store(value != nullptr && value[0] == '1', std::memory_order_relaxed);
}

[[nodiscard]] inline bool KeepRecreated() noexcept {
    return g_keep_recreated.load(std::memory_order_relaxed);
}

} // namespace RecreatedImageSwitches

/// What makes an image the same texture again: its GPU address, format and size.
struct RecreatedImageKey {
    GPUVAddr gpu_addr = 0;
    u32 format = 0;
    u32 width = 0;
    u32 height = 0;
    u32 depth = 0;

    [[nodiscard]] bool operator==(const RecreatedImageKey& other) const noexcept {
        return gpu_addr == other.gpu_addr && format == other.format && width == other.width &&
               height == other.height && depth == other.depth;
    }
};

struct RecreatedImageKeyHash {
    [[nodiscard]] std::size_t operator()(const RecreatedImageKey& key) const noexcept {
        u64 hash = 1469598103934665603ULL;
        const auto mix = [&hash](u64 value) {
            hash ^= value;
            hash *= 1099511628211ULL;
        };
        mix(key.gpu_addr);
        mix(key.format);
        mix(key.width);
        mix(key.height);
        mix(key.depth);
        return static_cast<std::size_t>(hash);
    }
};

[[nodiscard]] constexpr RecreatedImageKey MakeRecreatedImageKey(GPUVAddr gpu_addr, u32 format,
                                                                u32 width, u32 height,
                                                                u32 depth) noexcept {
    return RecreatedImageKey{gpu_addr, format, width, height, depth};
}

/// Notes when images with the same key are made and deleted, and counts the ones the aggressive
/// collector keeps (#138).
class RecreatedImageTracker {
public:
    /// Notes an image made at key in frame. Returns true if another image at the same key was
    /// noted within RecreatedWindowFrames before it.
    [[nodiscard]] bool NoteCreated(const RecreatedImageKey& key, u64 frame) {
        Prune(frame);
        const auto [it, inserted] = last_seen.try_emplace(key, frame);
        if (inserted) {
            return false;
        }
        const bool recreated = it->second <= frame && frame - it->second <= RecreatedWindowFrames;
        it->second = frame;
        return recreated;
    }

    /// Notes that an image at key was deleted in frame, so a new image at that key soon after is
    /// a re-creation.
    void NoteDeleted(const RecreatedImageKey& key, u64 frame) {
        Prune(frame);
        last_seen.insert_or_assign(key, frame);
    }

    /// Whether an image made in creation_frame is still inside its keep window in frame.
    [[nodiscard]] static bool Keeps(bool recreated, u64 creation_frame, u64 frame) noexcept {
        return recreated && creation_frame <= frame &&
               frame - creation_frame <= RecreatedWindowFrames;
    }

    /// Counts an image the aggressive collector kept in this log window.
    void NoteKept() noexcept {
        ++kept;
    }

    /// Returns the kept count once per RecreatedLogWindowFrames and resets it; nullopt otherwise.
    [[nodiscard]] std::optional<u64> TakeKeptLog(u64 frame) noexcept {
        if (frame < log_start) {
            log_start = frame;
            return std::nullopt;
        }
        if (frame - log_start < RecreatedLogWindowFrames) {
            return std::nullopt;
        }
        log_start = frame;
        const u64 count = kept;
        kept = 0;
        return count;
    }

private:
    void Prune(u64 frame) {
        if (frame <= RecreatedWindowFrames) {
            return;
        }
        const u64 cutoff = frame - RecreatedWindowFrames;
        for (auto it = last_seen.begin(); it != last_seen.end();) {
            if (it->second < cutoff) {
                it = last_seen.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::unordered_map<RecreatedImageKey, u64, RecreatedImageKeyHash> last_seen;
    u64 kept = 0;
    u64 log_start = 0;
};

} // namespace VideoCommon
