// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdlib>
#include <cstring>

#include "common/common_types.h"

// EDEN_NX2_DRAW_STATE_STATS=1: what a draw repeats from the draw before it on the back thread.
// A batching change needs consecutive draws that share the pipeline, the textures and the uniform
// buffers; this counts how often that holds, per frame and per window. Off by default.
namespace VideoCommon::DrawStateStats {

/// The state a draw would have to repeat for a batch to merge it with the draw before.
/// Each field belongs to exactly one category.
enum class Category : u8 {
    /// The graphics pipeline cache key: shader hashes, the fixed state enums, the render target
    /// formats, the depth and color write state and the topology.
    Pipeline,
    /// The sampled images and samplers the draw binds (its texture pool entries).
    Textures,
    /// The graphics uniform buffer ranges.
    Uniforms,
    /// The framebuffer the draw renders to, the vertex buffers and the indexed and indirect kind.
    Other,
    Count,
};

inline constexpr std::array<const char*, static_cast<size_t>(Category::Count)> category_names{
    "pipeline",
    "texture pool",
    "uniform buffers",
    "other state",
};

/// The draw path the rasterizer took for a draw.
enum class Path : u8 {
    Fast,  ///< The fast (delta) draw
    Plain, ///< The full resolve
    Count,
};

/// The key state of one draw, one hash per category.
struct DrawState {
    std::array<u64, static_cast<size_t>(Category::Count)> values{};

    [[nodiscard]] u64 operator[](Category category) const noexcept {
        return values[static_cast<size_t>(category)];
    }
};

/// Draws and the categories that changed since its count started.
struct Totals {
    std::array<u64, static_cast<size_t>(Path::Count)> draws{};
    std::array<u64, static_cast<size_t>(Category::Count)> changed{};
    /// Draws whose state matched the draw before them in every category, per path. A fast draw
    /// keeps the previous draw's sampled images, so its texture category repeats by construction.
    std::array<u64, static_cast<size_t>(Path::Count)> repeat_all{};
    /// Draws that had a draw before them to compare with, per path.
    std::array<u64, static_cast<size_t>(Path::Count)> compared{};
    /// Frames with at least one draw ended into these totals. A frame with no draw is not counted.
    u64 frames{};

    void Add(const Totals& other) noexcept;
};

/// Counts consecutive draws. A frame boundary ends the chain: the first draw of a frame has no
/// previous draw, because a batch cannot span a frame.
class Counter {
public:
    /// Notes one draw, comparing it with the draw before it in the same frame. Back thread only.
    void Note(const DrawState& state, Path path) noexcept;

    /// Ends the frame: adds its counts to the window when it had a draw, returns them and starts
    /// a new chain. Back thread only.
    Totals EndFrame() noexcept;

    /// Starts a new window. Back thread only.
    void ResetWindow() noexcept {
        window = {};
    }

    [[nodiscard]] const Totals& Window() const noexcept {
        return window;
    }

private:
    Totals frame{};
    Totals window{};
    DrawState previous{};
    bool has_previous{};
};

inline void Totals::Add(const Totals& other) noexcept {
    for (size_t path = 0; path < draws.size(); ++path) {
        draws[path] += other.draws[path];
        repeat_all[path] += other.repeat_all[path];
        compared[path] += other.compared[path];
    }
    for (size_t category = 0; category < changed.size(); ++category) {
        changed[category] += other.changed[category];
    }
    frames += other.frames;
}

inline void Counter::Note(const DrawState& state, Path path) noexcept {
    const size_t index = static_cast<size_t>(path);
    ++frame.draws[index];
    if (has_previous) {
        ++frame.compared[index];
        bool repeats_all = true;
        for (size_t category = 0; category < state.values.size(); ++category) {
            if (state.values[category] != previous.values[category]) {
                ++frame.changed[category];
                repeats_all = false;
            }
        }
        frame.repeat_all[index] += repeats_all ? 1 : 0;
    }
    previous = state;
    has_previous = true;
}

inline Totals Counter::EndFrame() noexcept {
    Totals ended = frame;
    const u64 draws = ended.draws[static_cast<size_t>(Path::Fast)] +
                      ended.draws[static_cast<size_t>(Path::Plain)];
    // A frame with no draw contributes nothing, so it does not count in the window's frames.
    if (draws != 0) {
        ended.frames = 1;
        window.Add(ended);
    }
    frame = {};
    // A batch cannot span a frame boundary: the next draw compares with nothing.
    has_previous = false;
    return ended;
}

/// The share of compared draws of `path` that repeated all state, or 0 when none compared.
[[nodiscard]] inline double RepeatShare(const Totals& totals, Path path) noexcept {
    const size_t index = static_cast<size_t>(path);
    return totals.compared[index] == 0 ? 0.0
                                       : static_cast<double>(totals.repeat_all[index]) /
                                             static_cast<double>(totals.compared[index]);
}

/// Whether a switch value turns the counter on.
[[nodiscard]] inline bool SwitchOn(const char* value) noexcept {
    return value != nullptr && std::strcmp(value, "1") == 0;
}

/// EDEN_NX2_DRAW_STATE_STATS=1, read once.
[[nodiscard]] inline bool Enabled() noexcept {
    static const bool enabled = SwitchOn(std::getenv("EDEN_NX2_DRAW_STATE_STATS"));
    return enabled;
}

} // namespace VideoCommon::DrawStateStats
