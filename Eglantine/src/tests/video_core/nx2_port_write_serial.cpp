// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/buffer_cache/memory_tracker_base.h"
#include "video_core/nx2_port_switches.h"

namespace {

struct DeviceTrackerStub {
    template <typename... Args>
    void UpdatePagesCachedCount(Args&&...) noexcept {}
    template <typename... Args>
    void UpdatePagesCachedBatch(Args&&...) noexcept {}
};

using MemoryTracker = VideoCommon::MemoryTrackerBase<DeviceTrackerStub>;

constexpr u64 kBase = u64{16} << 22;
constexpr u64 kPage = 4096;
constexpr u64 kFar = 0x100000;

/// Sets EDEN_NX2_PORT_WRITE_SERIAL for one case and clears it at the end, even after a failed check.
class ScopedWriteSerial {
public:
    explicit ScopedWriteSerial(const char* value) {
        setenv(Name, value, 1);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ~ScopedWriteSerial() {
        unsetenv(Name);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedWriteSerial(const ScopedWriteSerial&) = delete;
    ScopedWriteSerial& operator=(const ScopedWriteSerial&) = delete;

private:
    static constexpr const char* Name = "EDEN_NX2_PORT_WRITE_SERIAL";
};

} // namespace

// EDEN_NX2_PORT_WRITE_SERIAL (#157): off, CleanSince answers false for every range, so no
// caller takes a clean answer the switch did not earn.
TEST_CASE("CleanSince answers false with EDEN_NX2_PORT_WRITE_SERIAL off",
          "[video_core][nx2_port_157]") {
    unsetenv("EDEN_NX2_PORT_WRITE_SERIAL");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::WriteSerial());

    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    tracker.UnmarkRegionAsCpuModified(kBase, kPage);
    tracker.MarkRegionAsWrittenTracked(kBase, kPage);
    CHECK(tracker.ExternalCpuDirtySerial() == 0);
    CHECK(tracker.TrackedWriteSerial() == 0);
    CHECK_FALSE(tracker.CleanSince(tracker.ExternalCpuDirtySerial(), tracker.TrackedWriteSerial(),
                                   kBase, kPage));
}

// EDEN_NX2_PORT_WRITE_SERIAL (#157): a tracked engine write moves only the tracked serial, and
// CleanSince fails only for a range it overlaps. A CPU write moves the external serial, and it
// fails every range that saved it.
TEST_CASE("CleanSince follows tracked and CPU writes behind EDEN_NX2_PORT_WRITE_SERIAL",
          "[video_core][nx2_port_157]") {
    const ScopedWriteSerial on{"1"};
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    // Create the 4 MiB manager first, so its creation does not count as a write below.
    tracker.UnmarkRegionAsCpuModified(kBase, kPage);

    const u64 ext0 = tracker.ExternalCpuDirtySerial();
    const u64 trk0 = tracker.TrackedWriteSerial();
    CHECK(tracker.CleanSince(ext0, trk0, kBase, kPage));

    tracker.MarkRegionAsWrittenTracked(kBase, kPage);
    CHECK(tracker.TrackedWriteSerial() == trk0 + 1);
    CHECK(tracker.ExternalCpuDirtySerial() == ext0);
    CHECK_FALSE(tracker.CleanSince(ext0, trk0, kBase, kPage));
    CHECK(tracker.CleanSince(ext0, trk0, kBase + kFar, kPage));

    tracker.MarkRegionAsCpuModified(kBase + kFar, kPage);
    CHECK(tracker.ExternalCpuDirtySerial() == ext0 + 1);
    CHECK(tracker.TrackedWriteSerial() == trk0 + 1);
    CHECK_FALSE(tracker.CleanSince(ext0, trk0, kBase + kFar, kPage));

    const u64 ext1 = tracker.ExternalCpuDirtySerial();
    tracker.NoteExternalCpuWrite();
    CHECK(tracker.ExternalCpuDirtySerial() == ext1 + 1);
    CHECK_FALSE(tracker.CleanSince(ext1, trk0 + 1, kBase + 2 * kFar, kPage));
}

// EDEN_NX2_PORT_WRITE_SERIAL (#157): the tracked ring keeps 64 writes. A saved serial more than 64
// writes old answers false, even for a range no write touched.
TEST_CASE("CleanSince gives up past the 64-write tracked ring", "[video_core][nx2_port_157]") {
    const ScopedWriteSerial on{"1"};
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    tracker.UnmarkRegionAsCpuModified(kBase, kPage);

    const u64 ext = tracker.ExternalCpuDirtySerial();
    const u64 trk = tracker.TrackedWriteSerial();
    for (u64 i = 0; i < 65; ++i) {
        tracker.MarkRegionAsWrittenTracked(kBase + 3 * kFar, kPage);
    }
    CHECK(tracker.TrackedWriteSerial() == trk + 65);
    CHECK_FALSE(tracker.CleanSince(ext, trk, kBase + 5 * kFar, kPage));
}
