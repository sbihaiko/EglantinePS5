// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "video_core/nx2_inline_upload.h"
#include "video_core/nx2_port_switches.h"

// EDEN_NX2_PORT_INLINE_UPLOAD_SKIP (#38): the redundant inline upload skip of Lichii cc549b0d15
// (PR 3246). InlineMemoryFromGuest skips its second upload when SynchronizeBuffer already
// uploaded the bytes, the range lies in one page and no GPU-modified range covers it. The switch
// is off by default and read from the environment at start.
TEST_CASE("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP is off by default and read at start",
          "[video_core][nx2_port_inline_upload]") {
    using VideoCore::PortSwitches::InlineUploadSkip;
    unsetenv("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(InlineUploadSkip());
    setenv("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK(InlineUploadSkip());
    setenv("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP", "0", 1);
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(InlineUploadSkip());
    unsetenv("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP");
    VideoCore::PortSwitches::ReadSwitch();
    CHECK_FALSE(InlineUploadSkip());
}

// EDEN_NX2_PORT_INLINE_UPLOAD_SKIP (#38): the inline upload is skipped only when the
// synchronization uploaded something, the range stays in one page, and the range is not GPU
// modified. Any other case runs the upload as before.
TEST_CASE("The inline upload is skipped only after a single-page upload with no GPU modification",
          "[video_core][nx2_port_inline_upload]") {
    using VideoCommon::Nx2InlineUploadAlreadySynced;
    // Synchronize uploaded, one page, not GPU modified: skip.
    CHECK(Nx2InlineUploadAlreadySynced(false, true, false));
    // Synchronize uploaded nothing: upload as before.
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(true, true, false));
    // Range crosses a page boundary: upload as before.
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(false, false, false));
    // The range is GPU modified: upload as before.
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(false, true, true));
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(true, false, true));
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(true, true, true));
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(false, false, true));
    CHECK_FALSE(Nx2InlineUploadAlreadySynced(true, false, false));
}
