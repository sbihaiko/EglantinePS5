// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_draw_state_stats.h"

namespace {

using namespace VideoCommon::DrawStateStats;

constexpr size_t Index(Category category) {
    return static_cast<size_t>(category);
}

constexpr size_t Index(Path path) {
    return static_cast<size_t>(path);
}

/// A draw whose four categories all differ from `base`'s.
DrawState Key(u64 pipeline, u64 textures, u64 uniforms, u64 other) {
    return DrawState{.values = {pipeline, textures, uniforms, other}};
}

} // Anonymous namespace

TEST_CASE("DrawStateStats: the first draw of a frame has nothing to compare with", "[video_core]") {
    Counter counter;
    counter.Note(Key(0x10, 0x20, 0x30, 0x40), Path::Plain);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.draws[Index(Path::Plain)] == 1);
    REQUIRE(frame.draws[Index(Path::Fast)] == 0);
    REQUIRE(frame.compared[Index(Path::Plain)] == 0);
    REQUIRE(frame.repeat_all[Index(Path::Plain)] == 0);
    for (size_t category = 0; category < Index(Category::Count); ++category) {
        REQUIRE(frame.changed[category] == 0);
    }
    REQUIRE(frame.frames == 1);
}

TEST_CASE("DrawStateStats: a draw that matches the one before it repeats all state",
          "[video_core]") {
    Counter counter;
    const DrawState state = Key(0x10, 0x20, 0x30, 0x40);
    counter.Note(state, Path::Fast);
    counter.Note(state, Path::Plain);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.draws[Index(Path::Fast)] == 1);
    REQUIRE(frame.draws[Index(Path::Plain)] == 1);
    REQUIRE(frame.compared[Index(Path::Plain)] == 1);
    REQUIRE(frame.repeat_all[Index(Path::Plain)] == 1);
    for (size_t category = 0; category < Index(Category::Count); ++category) {
        REQUIRE(frame.changed[category] == 0);
    }
    REQUIRE(RepeatShare(frame, Path::Plain) == 1.0);
}

TEST_CASE("DrawStateStats: each category that changed is counted", "[video_core]") {
    Counter counter;
    const DrawState base = Key(1, 2, 3, 4);
    counter.Note(base, Path::Fast);
    // Only the pipeline changed.
    counter.Note(Key(9, 2, 3, 4), Path::Fast);
    // Only the texture pool changed, against the draw before it.
    counter.Note(Key(9, 8, 3, 4), Path::Fast);
    // Only the uniform buffers changed.
    counter.Note(Key(9, 8, 7, 4), Path::Fast);
    // Only the other state changed.
    counter.Note(Key(9, 8, 7, 6), Path::Plain);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.repeat_all[Index(Path::Fast)] + frame.repeat_all[Index(Path::Plain)] == 0);
    REQUIRE(frame.compared[Index(Path::Fast)] + frame.compared[Index(Path::Plain)] == 4);
    REQUIRE(frame.changed[Index(Category::Pipeline)] == 1);
    REQUIRE(frame.changed[Index(Category::Textures)] == 1);
    REQUIRE(frame.changed[Index(Category::Uniforms)] == 1);
    REQUIRE(frame.changed[Index(Category::Other)] == 1);
}

TEST_CASE("DrawStateStats: a draw changes several categories at once", "[video_core]") {
    Counter counter;
    counter.Note(Key(1, 2, 3, 4), Path::Fast);
    // The pipeline and the uniform buffers both changed.
    counter.Note(Key(9, 2, 7, 4), Path::Fast);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.compared[Index(Path::Fast)] == 1);
    REQUIRE(frame.repeat_all[Index(Path::Fast)] == 0);
    REQUIRE(frame.changed[Index(Category::Pipeline)] == 1);
    REQUIRE(frame.changed[Index(Category::Textures)] == 0);
    REQUIRE(frame.changed[Index(Category::Uniforms)] == 1);
    REQUIRE(frame.changed[Index(Category::Other)] == 0);
}

TEST_CASE("DrawStateStats: the repeat share is repeats over draws compared", "[video_core]") {
    Counter counter;
    const DrawState a = Key(1, 2, 3, 4);
    const DrawState b = Key(9, 2, 3, 4);
    // a, a, b, b: the first has no previous, then a repeat, a change and a repeat.
    counter.Note(a, Path::Fast);
    counter.Note(a, Path::Fast);
    counter.Note(b, Path::Fast);
    counter.Note(b, Path::Fast);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.compared[Index(Path::Fast)] == 3);
    REQUIRE(frame.repeat_all[Index(Path::Fast)] == 2);
    REQUIRE(RepeatShare(frame, Path::Fast) == 2.0 / 3.0);
}

TEST_CASE("DrawStateStats: the share is zero when no draw had a previous one", "[video_core]") {
    Counter counter;
    counter.Note(Key(1, 2, 3, 4), Path::Plain);
    const Totals frame = counter.EndFrame();
    REQUIRE(RepeatShare(frame, Path::Plain) == 0.0);
}

TEST_CASE("DrawStateStats: a frame boundary starts a new chain and the window adds frames",
          "[video_core]") {
    Counter counter;
    const DrawState state = Key(1, 2, 3, 4);
    counter.Note(state, Path::Fast);
    counter.Note(state, Path::Fast);
    const Totals first = counter.EndFrame();
    REQUIRE(first.compared[Index(Path::Fast)] == 1);
    REQUIRE(first.repeat_all[Index(Path::Fast)] == 1);

    // The first draw of the next frame compares with nothing: a batch cannot span a frame.
    counter.Note(state, Path::Fast);
    const Totals second = counter.EndFrame();
    REQUIRE(second.compared[Index(Path::Fast)] == 0);
    REQUIRE(second.repeat_all[Index(Path::Fast)] == 0);

    const Totals& window = counter.Window();
    REQUIRE(window.frames == 2);
    REQUIRE(window.draws[Index(Path::Fast)] == 3);
    REQUIRE(window.draws[Index(Path::Plain)] == 0);
    REQUIRE(window.compared[Index(Path::Fast)] == 1);
    REQUIRE(window.repeat_all[Index(Path::Fast)] == 1);
}

TEST_CASE("DrawStateStats: resetting the window starts it over", "[video_core]") {
    Counter counter;
    const DrawState state = Key(1, 2, 3, 4);
    counter.Note(state, Path::Plain);
    counter.Note(state, Path::Plain);
    counter.EndFrame();
    REQUIRE(counter.Window().draws[Index(Path::Plain)] == 2);
    counter.ResetWindow();
    const Totals& window = counter.Window();
    REQUIRE(window.draws[Index(Path::Plain)] == 0);
    REQUIRE(window.compared[Index(Path::Plain)] == 0);
    REQUIRE(window.repeat_all[Index(Path::Plain)] == 0);
    REQUIRE(window.frames == 0);
}

TEST_CASE("DrawStateStats: a frame with no draw is not counted in the window", "[video_core]") {
    Counter counter;
    const Totals empty = counter.EndFrame();
    REQUIRE(empty.frames == 0);
    REQUIRE(counter.Window().frames == 0);

    const DrawState state = Key(1, 2, 3, 4);
    counter.Note(state, Path::Plain);
    const Totals used = counter.EndFrame();
    REQUIRE(used.frames == 1);
    REQUIRE(counter.Window().frames == 1);
}

TEST_CASE("DrawStateStats: the repeat share of each path is counted apart", "[video_core]") {
    Counter counter;
    const DrawState a = Key(1, 2, 3, 4);
    const DrawState b = Key(9, 2, 3, 4);
    // A fast repeat, then two plain draws that change pipeline and then repeat it.
    counter.Note(a, Path::Fast);
    counter.Note(a, Path::Fast);
    counter.Note(b, Path::Plain);
    counter.Note(b, Path::Plain);
    const Totals frame = counter.EndFrame();
    REQUIRE(frame.compared[Index(Path::Fast)] == 1);
    REQUIRE(frame.compared[Index(Path::Plain)] == 2);
    REQUIRE(RepeatShare(frame, Path::Fast) == 1.0);
    // The first plain draw changed the pipeline; the second repeated it.
    REQUIRE(RepeatShare(frame, Path::Plain) == 0.5);
    REQUIRE(frame.changed[Index(Category::Pipeline)] == 1);
}

TEST_CASE("DrawStateStats: only the value 1 turns the switch on", "[video_core]") {
    REQUIRE(SwitchOn("1"));
    REQUIRE_FALSE(SwitchOn(nullptr));
    REQUIRE_FALSE(SwitchOn(""));
    REQUIRE_FALSE(SwitchOn("0"));
    REQUIRE_FALSE(SwitchOn("true"));
}
