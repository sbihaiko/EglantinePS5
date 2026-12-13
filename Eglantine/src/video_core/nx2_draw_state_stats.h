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
enum class Category : u8 {
    Pipeline, ///< The graphics pipeline object
    Textures, ///< The sampled images and samplers (the texture pool entries they bind)
    Uniforms, ///< The graphics uniform buffer ranges
    Other,    ///< Render targets, vertex buffers, topology and the draw kind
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
    /// Draws whose state matched the draw before them in every category.
    u64 repeat_all{};
    /// Draws that had a draw before them to compare with.
    u64 compared{};
    /// Frames ended into these totals.
    u64 frames{};

    void Add(const Totals& other) noexcept;
};

/// Counts consecutive draws. A frame boundary ends the chain: the first draw of a frame has no
/// previous draw, because a batch cannot span a frame.
class Counter {
public:
    /// Notes one draw, comparing it with the draw before it in the same frame.
    void Note(const DrawState& state, Path path) noexcept;

    /// Ends the frame: adds its counts to the window, returns them and starts a new chain.
    Totals EndFrame() noexcept;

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
    }
    for (size_t category = 0; category < changed.size(); ++category) {
        changed[category] += other.changed[category];
    }
    repeat_all += other.repeat_all;
    compared += other.compared;
    frames += other.frames;
}

inline void Counter::Note(const DrawState& state, Path path) noexcept {
    ++frame.draws[static_cast<size_t>(path)];
    if (has_previous) {
        ++frame.compared;
        bool repeats_all = true;
        for (size_t category = 0; category < state.values.size(); ++category) {
            if (state.values[category] != previous.values[category]) {
                ++frame.changed[category];
                repeats_all = false;
            }
        }
        frame.repeat_all += repeats_all ? 1 : 0;
    }
    previous = state;
    has_previous = true;
}

inline Totals Counter::EndFrame() noexcept {
    frame.frames = 1;
    window.Add(frame);
    const Totals ended = frame;
    frame = {};
    // A batch cannot span a frame boundary: the next draw compares with nothing.
    has_previous = false;
    return ended;
}

/// The share of compared draws that repeated all state, or 0 when none compared.
[[nodiscard]] inline double RepeatShare(const Totals& totals) noexcept {
    return totals.compared == 0
               ? 0.0
               : static_cast<double>(totals.repeat_all) / static_cast<double>(totals.compared);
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
