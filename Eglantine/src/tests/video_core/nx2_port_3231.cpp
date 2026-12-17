// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/scope_exit.h"
#include "video_core/buffer_cache/memory_tracker_base.h"
#include "video_core/nx2_back_cache.h"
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

/// Arms one switch the way a user does, through the environment and the central switch read, and
/// puts both back when the case ends, even after a failed requirement: a switch read is
/// process-wide, so a case that leaves it set changes the next case.
class ScopedEnvSwitch {
public:
    explicit ScopedEnvSwitch(const char* name_) : name{name_} {
        if (const char* const previous = std::getenv(name); previous != nullptr) {
            saved = previous;
        }
        setenv(name, "1", 1);
        VideoCore::PortSwitches::ReadSwitch();
    }
    ~ScopedEnvSwitch() {
        if (saved) {
            setenv(name, saved->c_str(), 1);
        } else {
            unsetenv(name);
        }
        VideoCore::PortSwitches::ReadSwitch();
    }
    ScopedEnvSwitch(const ScopedEnvSwitch&) = delete;
    ScopedEnvSwitch& operator=(const ScopedEnvSwitch&) = delete;

private:
    const char* name;
    std::optional<std::string> saved;
};

} // namespace

// SPEC 29, #158: the switches of Lichii PR 3231 (zortos293/Lichii nx2 05c43ff125). Each is off by
// default and read from the environment at start.
TEST_CASE("The PR 3231 port switches are off by default and read at start",
          "[video_core][nx2_port_3231]") {
    using namespace VideoCore::PortSwitches;
    SCOPE_EXIT {
        unsetenv("EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK");
        unsetenv("EDEN_NX2_PORT_NOTE_TRACKED_WRITE");
        unsetenv("EDEN_NX2_PORT_WAIT_UNTIL_ON_ENGINE");
        unsetenv("EDEN_NX2_PORT_GPU_CHANGED");
        unsetenv("EDEN_NX2_PORT_CUR_DEL");
        ReadSwitch();
    };
    struct SwitchCase {
        const char* name;
        bool (*read)() noexcept;
    };
    const SwitchCase switches[] = {
        {"EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK", &VertexBindFastCheck},
        {"EDEN_NX2_PORT_NOTE_TRACKED_WRITE", &NoteTrackedWrite},
        {"EDEN_NX2_PORT_WAIT_UNTIL_ON_ENGINE", &WaitUntilOnEngine},
        {"EDEN_NX2_PORT_GPU_CHANGED", &GpuChanged},
        {"EDEN_NX2_PORT_CUR_DEL", &CurDel},
    };
    for (const SwitchCase& sw : switches) {
        INFO(sw.name);
        unsetenv(sw.name);
        ReadSwitch();
        CHECK_FALSE(sw.read());
        setenv(sw.name, "1", 1);
        ReadSwitch();
        CHECK(sw.read());
        setenv(sw.name, "0", 1);
        ReadSwitch();
        CHECK_FALSE(sw.read());
        unsetenv(sw.name);
        ReadSwitch();
        CHECK_FALSE(sw.read());
    }
}

// EDEN_NX2_PORT_NOTE_TRACKED_WRITE (#158): off, NoteTrackedWrite leaves the tracker as it was,
// even with EDEN_NX2_PORT_WRITE_SERIAL on.
TEST_CASE("NoteTrackedWrite does nothing with EDEN_NX2_PORT_NOTE_TRACKED_WRITE off",
          "[video_core][nx2_port_3231]") {
    unsetenv("EDEN_NX2_PORT_NOTE_TRACKED_WRITE");
    VideoCore::PortSwitches::ReadSwitch();
    const ScopedEnvSwitch write_serial{"EDEN_NX2_PORT_WRITE_SERIAL"};
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    tracker.UnmarkRegionAsCpuModified(kBase, kPage);
    const u64 ext = tracker.ExternalCpuDirtySerial();
    const u64 tracked = tracker.TrackedWriteSerial();
    const u64 cpu = tracker.CpuDirtySerial();
    tracker.NoteTrackedWrite(kBase, kPage);
    CHECK(tracker.ExternalCpuDirtySerial() == ext);
    CHECK(tracker.TrackedWriteSerial() == tracked);
    CHECK(tracker.CpuDirtySerial() == cpu);
    CHECK(tracker.CleanSince(ext, tracked, kBase, kPage));
}

// EDEN_NX2_PORT_NOTE_TRACKED_WRITE (#158): on, a tracked write records its range, moves the CPU
// and tracked serials, and leaves the external CPU serial alone. A zero size writes nothing.
TEST_CASE("NoteTrackedWrite records a tracked write without moving the external serial",
          "[video_core][nx2_port_3231]") {
    unsetenv("EDEN_NX2_PORT_NOTE_TRACKED_WRITE");
    VideoCore::PortSwitches::ReadSwitch();
    const ScopedEnvSwitch note_tracked_write{"EDEN_NX2_PORT_NOTE_TRACKED_WRITE"};
    const ScopedEnvSwitch write_serial{"EDEN_NX2_PORT_WRITE_SERIAL"};
    REQUIRE(VideoCore::PortSwitches::NoteTrackedWrite());
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    tracker.UnmarkRegionAsCpuModified(kBase, kPage);
    const u64 ext = tracker.ExternalCpuDirtySerial();
    const u64 tracked = tracker.TrackedWriteSerial();
    const u64 cpu = tracker.CpuDirtySerial();
    tracker.NoteTrackedWrite(kBase, kPage);
    CHECK(tracker.ExternalCpuDirtySerial() == ext);
    CHECK(tracker.TrackedWriteSerial() == tracked + 1);
    CHECK(tracker.CpuDirtySerial() == cpu + 1);
    CHECK_FALSE(tracker.CleanSince(ext, tracked, kBase, kPage));
    CHECK(tracker.CleanSince(ext, tracked, kBase + kFar, kPage));
    CHECK(tracker.CleanSince(ext, tracked + 1, kBase, kPage));
    tracker.NoteTrackedWrite(kBase + kFar, 0);
    CHECK(tracker.TrackedWriteSerial() == tracked + 1);
    CHECK(tracker.CpuDirtySerial() == cpu + 1);
}

// EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK (#158): off, the GPU dirty serial stays zero and the GPU
// modified paths do not move it.
TEST_CASE("GpuDirtySerial stays zero with EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK off",
          "[video_core][nx2_port_3231]") {
    unsetenv("EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK");
    VideoCore::PortSwitches::ReadSwitch();
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    CHECK(tracker.GpuDirtySerial() == 0);
    const auto noop = [](u64, u64) {};
    tracker.MarkRegionAsGpuModified(kBase, kPage);
    tracker.UnmarkRegionAsGpuModified(kBase, kPage);
    tracker.ForEachDownloadRange(kBase, kPage, false, noop);
    tracker.ForEachDownloadRange(kBase, kPage, true, noop);
    tracker.ForEachDownloadRangeAndClear(kBase, kPage, noop);
    CHECK(tracker.GpuDirtySerial() == 0);
}

// EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK (#158): on, the GPU dirty serial moves on every GPU
// modified change: mark, unmark, and a download clear. A read-only download walk leaves it.
TEST_CASE("GpuDirtySerial moves on GPU modified changes behind EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK",
          "[video_core][nx2_port_3231]") {
    unsetenv("EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK");
    VideoCore::PortSwitches::ReadSwitch();
    const ScopedEnvSwitch vertex_bind_fast_check{"EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK"};
    REQUIRE(VideoCore::PortSwitches::VertexBindFastCheck());
    DeviceTrackerStub device;
    MemoryTracker tracker{device};
    const u64 initial = tracker.GpuDirtySerial();
    REQUIRE(initial != 0);
    const auto noop = [](u64, u64) {};
    tracker.MarkRegionAsGpuModified(kBase, kPage);
    CHECK(tracker.GpuDirtySerial() == initial + 1);
    tracker.UnmarkRegionAsGpuModified(kBase, kPage);
    CHECK(tracker.GpuDirtySerial() == initial + 2);
    tracker.ForEachDownloadRange(kBase, kPage, false, noop);
    CHECK(tracker.GpuDirtySerial() == initial + 2);
    tracker.ForEachDownloadRange(kBase, kPage, true, noop);
    CHECK(tracker.GpuDirtySerial() == initial + 3);
    tracker.ForEachDownloadRangeAndClear(kBase, kPage, noop);
    CHECK(tracker.GpuDirtySerial() == initial + 4);
}


// EDEN_NX2_PORT_GPU_CHANGED (#158): a GPU serial change keeps the back cache and revalidates
// only the watched constant buffer spans against the GPU-written bitmap.
TEST_CASE("GpuChanged revalidates watched constant buffers after a GPU serial change",
          "[video_core][nx2_port_3231]") {
    using namespace VideoCommon::Nx2BackCache;
    unsetenv("EDEN_NX2_PORT_GPU_CHANGED");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::GpuChanged());
    CHECK_FALSE(GpuChanged(false, 4, 5));
    const ScopedEnvSwitch gpu_changed_switch{"EDEN_NX2_PORT_GPU_CHANGED"};
    REQUIRE(VideoCore::PortSwitches::GpuChanged());
    CHECK_FALSE(GpuChanged(VideoCore::PortSwitches::GpuChanged(), 4, 4));
    CHECK(GpuChanged(VideoCore::PortSwitches::GpuChanged(), 4, 5));

    const CbufSnapshot snap{
        .stage = 2,
        .slot = 1,
        .single_page = true,
        .gpu_addr = 0x20000000,
        .dev_addr = 0x30000000,
        .size = 256,
        .watch_size = 16,
    };
    const CbufCurrent same{.enabled = true, .address = 0x20000000, .size = 256};
    int gpu_scans = 0;
    int clean_checks = 0;
    const auto clean = [&clean_checks](DAddr, u64) {
        ++clean_checks;
        return true;
    };
    const auto gpu_written = [&gpu_scans](DAddr, u64) {
        ++gpu_scans;
        return true;
    };
    const auto gpu_clean = [&gpu_scans](DAddr, u64) {
        ++gpu_scans;
        return false;
    };
    // A GPU serial change alone keeps a watched span no GPU write touched.
    CHECK(CbufStillHolds(snap, same, true, true, gpu_clean, clean));
    CHECK(gpu_scans == 1);
    CHECK(clean_checks == 0);
    // A GPU-written watched page invalidates it.
    CHECK_FALSE(CbufStillHolds(snap, same, true, true, gpu_written, clean));
    CHECK(gpu_scans == 2);
    // Without a GPU serial change the bitmap is not consulted.
    CHECK(CbufStillHolds(snap, same, false, true, gpu_written, clean));
    CHECK(gpu_scans == 2);
    // A tracked write checks the span through CleanSince.
    CHECK_FALSE(CbufStillHolds(snap, same, false, false, gpu_written,
                               [&clean_checks](DAddr, u64) {
                                   ++clean_checks;
                                   return false;
                               }));
    CHECK(clean_checks == 1);
    CHECK(gpu_scans == 2);
    // An unbacked multi-page span cannot be revalidated after a GPU change.
    CbufSnapshot multi = snap;
    multi.single_page = false;
    CHECK_FALSE(CbufStillHolds(multi, same, true, true, gpu_written, clean));
    CHECK_FALSE(CbufStillHolds(snap, CbufCurrent{.enabled = false, .address = 0, .size = 0},
                                true, true, gpu_written, clean));
    CbufSnapshot stale = snap;
    stale.gpu_addr += 4096;
    CHECK_FALSE(CbufStillHolds(stale, same, false, true, gpu_written, clean));
    // No watched bytes: nothing to revalidate.
    CbufSnapshot empty = snap;
    empty.watch_size = 0;
    CHECK(CbufStillHolds(empty, same, true, true, gpu_written, clean));
    CHECK(gpu_scans == 2);
}

// EDEN_NX2_PORT_GPU_CHANGED (#158): a cache with indirect reads rejects the hit until both the
// GPU serial and the tracked writes hold.
TEST_CASE("Indirect-read back caches reject a GPU change behind EDEN_NX2_PORT_GPU_CHANGED",
          "[video_core][nx2_port_3231]") {
    using VideoCommon::Nx2BackCache::CanCheckIndirect;
    CHECK(CanCheckIndirect(false, true, false));
    CHECK(CanCheckIndirect(true, false, true));
    CHECK_FALSE(CanCheckIndirect(true, true, true));
    CHECK_FALSE(CanCheckIndirect(true, false, false));
}

// EDEN_NX2_PORT_CUR_DEL (#158): the back reads BufferDeletions once after the buffer updates.
TEST_CASE("RefreshDeletions reads BufferDeletions once behind EDEN_NX2_PORT_CUR_DEL",
          "[video_core][nx2_port_3231]") {
    using VideoCommon::Nx2BackCache::RefreshDeletions;
    unsetenv("EDEN_NX2_PORT_CUR_DEL");
    VideoCore::PortSwitches::ReadSwitch();
    REQUIRE_FALSE(VideoCore::PortSwitches::CurDel());
    int reads = 0;
    const auto read_nine = [&reads]() -> u64 {
        ++reads;
        return 9;
    };
    // On: one read, whether the serial changed or not.
    CHECK(RefreshDeletions(true, 7, read_nine) == 9);
    CHECK(reads == 1);
    reads = 0;
    CHECK(RefreshDeletions(true, 9, read_nine) == 9);
    CHECK(reads == 1);
    // Off: the pre-PR path reads again only when the first value differs.
    reads = 0;
    CHECK(RefreshDeletions(false, 7, read_nine) == 9);
    CHECK(reads == 2);
    reads = 0;
    CHECK(RefreshDeletions(false, 9, read_nine) == 9);
    CHECK(reads == 1);
    const ScopedEnvSwitch cur_del_switch{"EDEN_NX2_PORT_CUR_DEL"};
    REQUIRE(VideoCore::PortSwitches::CurDel());
    reads = 0;
    CHECK(RefreshDeletions(VideoCore::PortSwitches::CurDel(), 7, read_nine) == 9);
    CHECK(reads == 1);
}
