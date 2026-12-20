// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Issue #217: Mario Kart World z-fights with EDEN_NX2_RENDER_FOLLOWER=1 and correct with it off.
// With the follower owning the scheduler, GPURender serves a deferred scheduler flush outside a
// lent call and invalidates the next command buffer's depth state on the channel's engine dirty
// flags. The back writes those flags with plain read-modify-write state-block stores, so a store
// that loaded the flags before the flush overwrites the invalidation bits: the next draw keeps
// stale depth state. The same flush with the follower off writes on the owning thread and keeps
// the bits.

#include <catch2/catch_test_macros.hpp>

#include "video_core/dirty_flags.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/nx2_render_flags.h"
#include "video_core/nx2_render_view.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

namespace {

using Flags = Tegra::Engines::Maxwell3D::DirtyState::Flags;
using VideoCommon::Nx2RenderFlags::Hold;
using VideoCommon::Nx2RenderFlags::SharedOnRender;

/// The invalidation bits of a new command buffer that hold the depth state a draw needs.
Flags DepthInvalidation() {
    Flags flags;
    flags.set(Vulkan::Dirty::DepthTestEnable);
    flags.set(Vulkan::Dirty::DepthWriteEnable);
    flags.set(Vulkan::Dirty::DepthCompareOp);
    flags.set(Vulkan::Dirty::DepthBias);
    flags.set(Vulkan::Dirty::DepthBiasEnable);
    flags.set(Vulkan::Dirty::StateEnable);
    flags.set(Vulkan::Dirty::Viewports);
    flags.set(Vulkan::Dirty::Scissors);
    flags.set(Vulkan::Dirty::StencilTestEnable);
    flags.set(VideoCommon::Dirty::VertexBuffers);
    flags.set(VideoCommon::Dirty::VertexBuffer0);
    return flags;
}

/// Flags a back state-block store sets, disjoint from the depth invalidation.
Flags BackStateWrite() {
    Flags flags;
    flags.set(VideoCommon::Dirty::Shaders);
    flags.set(Vulkan::Dirty::ViewportSwizzles);
    return flags;
}

} // namespace

TEST_CASE("A render follower flush on GPURender is shared with the back only outside a lent call",
          "[video_core][nx2_render_flags]") {
    // Follower owning the scheduler on GPURender, outside a lent call, on the engine flags.
    CHECK(SharedOnRender(true, true, true, false));
    // Inside a lent call the back is parked waiting for GPURender.
    CHECK_FALSE(SharedOnRender(true, true, true, true));
    // Follower off: the owning thread writes the flags alone.
    CHECK_FALSE(SharedOnRender(true, false, false, false));
    // With the follower on but the scheduler not owned, GPURender writes alone.
    CHECK_FALSE(SharedOnRender(true, true, false, false));
    // The view's flags are GPURender's alone; the back never writes them.
    CHECK_FALSE(SharedOnRender(false, true, true, false));
    // The back itself writes the engine flags while owning them.
    CHECK_FALSE(SharedOnRender(true, false, true, false));
}

TEST_CASE("Follower on: a flush invalidation survives the back's state-block write like follower off",
          "[video_core][nx2_render_flags]") {
    const Flags invalidation = DepthInvalidation();
    const Flags state_write = BackStateWrite();
    REQUIRE((invalidation & state_write).none());

    // Follower off reference: the owning thread invalidates the engine flags directly, then the
    // back's state-block write ORs its bits into them.
    Flags off_engine;
    off_engine.set(VideoCommon::Dirty::Shaders);
    Hold off_hold;
    const bool off_shared = SharedOnRender(true, false, false, false);
    CHECK_FALSE(off_shared);
    CHECK_FALSE(off_hold.Invalidate(off_engine, invalidation, off_shared));
    off_engine |= state_write;
    CHECK_FALSE(off_hold.Pending());
    CHECK_FALSE(off_hold.Merge(off_engine));

    // Follower on: the back loads the flags for a state-block store, then GPURender serves the
    // deferred scheduler flush while the back runs, then the back stores its loaded flags OR its
    // state bits, overwriting what GPURender would have written directly.
    Flags on_engine;
    on_engine.set(VideoCommon::Dirty::Shaders);
    Hold hold;
    const bool shared = SharedOnRender(true, true, true, false);
    CHECK(shared);
    const Flags back_load = on_engine;
    const bool held = hold.Invalidate(on_engine, invalidation, shared);
    CHECK(held);
    CHECK(hold.Pending());
    // GPURender did not touch the flags the back is running on.
    CHECK_FALSE(on_engine.test(Vulkan::Dirty::DepthTestEnable));
    Flags back_store = back_load;
    back_store |= state_write;
    on_engine = back_store;
    // At the next safe point (the back's next draw or clear, or GPURender inside a lent call) the
    // held invalidation lands.
    CHECK(hold.Merge(on_engine));
    CHECK_FALSE(hold.Pending());
    CHECK_FALSE(hold.Merge(on_engine));

    // Every depth invalidation bit survives, and the result matches the follower-off flags.
    CHECK(on_engine.test(Vulkan::Dirty::DepthTestEnable));
    CHECK(on_engine.test(Vulkan::Dirty::DepthWriteEnable));
    CHECK(on_engine.test(Vulkan::Dirty::DepthCompareOp));
    CHECK(on_engine.test(Vulkan::Dirty::DepthBias));
    CHECK(on_engine.test(Vulkan::Dirty::DepthBiasEnable));
    CHECK(on_engine.test(Vulkan::Dirty::StateEnable));
    CHECK(on_engine.test(Vulkan::Dirty::Viewports));
    CHECK(on_engine.test(Vulkan::Dirty::Scissors));
    CHECK(on_engine.test(Vulkan::Dirty::StencilTestEnable));
    CHECK(on_engine == off_engine);
}

TEST_CASE("Follower on: the view takes the forwarded depth invalidation at its next unlent draw",
          "[video_core][nx2_render_flags]") {
    const Flags invalidation = DepthInvalidation();
    Flags engine;
    Hold hold;
    const bool shared = SharedOnRender(true, true, true, false);
    CHECK(shared);
    const bool held = hold.Invalidate(engine, invalidation, shared);
    CHECK(held);
    if (held) {
        hold.HoldView(invalidation);
    }
    Flags view_flags;
    view_flags.set(Vulkan::Dirty::ViewportSwizzles);
    CHECK(hold.ApplyView(view_flags, VideoCommon::Nx2RenderView::Forwarded()));
    CHECK_FALSE(hold.ViewPending());
    CHECK_FALSE(hold.ApplyView(view_flags, VideoCommon::Nx2RenderView::Forwarded()));
    // The forwarded depth state is dirty on the view for the next unlent draw.
    CHECK(view_flags.test(Vulkan::Dirty::DepthTestEnable));
    CHECK(view_flags.test(Vulkan::Dirty::DepthWriteEnable));
    CHECK(view_flags.test(Vulkan::Dirty::DepthCompareOp));
    CHECK(view_flags.test(Vulkan::Dirty::DepthBias));
    CHECK(view_flags.test(Vulkan::Dirty::DepthBiasEnable));
    CHECK(view_flags.test(Vulkan::Dirty::StateEnable));
    CHECK(view_flags.test(Vulkan::Dirty::Viewports));
    CHECK(view_flags.test(Vulkan::Dirty::Scissors));
    CHECK(view_flags.test(Vulkan::Dirty::StencilTestEnable));
    CHECK(view_flags.test(VideoCommon::Dirty::VertexBuffers));
    CHECK(view_flags.test(Vulkan::Dirty::ViewportSwizzles));
    // The back's per-binding vertex buffer flags stay on the engine flags.
    CHECK_FALSE(view_flags.test(VideoCommon::Dirty::VertexBuffer0));
}

TEST_CASE("Follower on: a second flush before the safe point keeps both invalidations",
          "[video_core][nx2_render_flags]") {
    Flags engine;
    engine.set(VideoCommon::Dirty::Shaders);
    Hold hold;
    Flags first;
    first.set(Vulkan::Dirty::DepthTestEnable);
    Flags second;
    second.set(Vulkan::Dirty::DepthWriteEnable);
    Flags state_write;
    state_write.set(Vulkan::Dirty::ViewportSwizzles);
    CHECK(hold.Invalidate(engine, first, true));
    CHECK(hold.Invalidate(engine, second, true));
    Flags stale = engine;
    stale |= state_write;
    engine = stale;
    CHECK(engine.test(VideoCommon::Dirty::Shaders));
    CHECK(engine.test(Vulkan::Dirty::ViewportSwizzles));
    CHECK(hold.Merge(engine));
    CHECK(engine.test(Vulkan::Dirty::DepthTestEnable));
    CHECK(engine.test(Vulkan::Dirty::DepthWriteEnable));
    CHECK_FALSE(hold.Pending());
}
