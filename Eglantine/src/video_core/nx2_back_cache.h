// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utility>

#include "common/common_types.h"

// SPEC 29, #158: back-cache decisions of Lichii 05c43ff125 (zortos293/Lichii nx2, PR 3231).
// EDEN_NX2_PORT_GPU_CHANGED=1 lets GraphicsPipeline::ConfigureBack keep its resolved handles over
// a GPU dirty serial change and revalidate only the watched constant buffer spans;
// EDEN_NX2_PORT_CUR_DEL=1 reads BufferDeletions once after the buffer updates. Both switches are
// off by default and read once at start.
namespace VideoCommon::Nx2BackCache {

/// A constant buffer watched by the back handle cache: the slot, its bound range at resolve time,
/// and the device address of the watched byte span when that span stays inside one device page.
struct CbufSnapshot {
    u8 stage{};
    u8 slot{};
    bool single_page{};
    GPUVAddr gpu_addr{};
    DAddr dev_addr{};
    u32 size{};
    u32 watch_size{};
};

/// The constant buffer binding as the engine holds it now.
struct CbufCurrent {
    bool enabled{};
    GPUVAddr address{};
    u32 size{};
};

/// True when the GPU dirty serial moved since the cache resolved its handles. Off, false.
[[nodiscard]] inline bool GpuChanged(bool enabled, u64 cached_serial, u64 gpu_serial) noexcept {
    return enabled && cached_serial != gpu_serial;
}

/// Lichii's indirect-read rule: a cache whose handles came through handle programs or indirect
/// storage pointers survives only while the GPU serial holds and no tracked write landed.
[[nodiscard]] inline bool CanCheckIndirect(bool back_has_indirect_reads, bool gpu_changed,
                                           bool no_tracked_writes) noexcept {
    return !back_has_indirect_reads || (!gpu_changed && no_tracked_writes);
}

/// Whether a watched constant buffer span still holds. A changed binding invalidates the cache.
/// A GPU serial change revalidates the span with `may_be_gpu_written`; changed tracked writes
/// revalidate it with `clean_since`. Without either, the span needs no memory check.
template <typename MayBeGpuWritten, typename CleanSince>
[[nodiscard]] inline bool CbufStillHolds(const CbufSnapshot& snap, const CbufCurrent& cur,
                                         bool gpu_changed, bool no_tracked_writes,
                                         MayBeGpuWritten&& may_be_gpu_written,
                                         CleanSince&& clean_since) {
    const u32 cur_size = cur.enabled ? cur.size : 0;
    const GPUVAddr cur_addr = cur.enabled ? cur.address : 0;
    if (cur_size != snap.size || cur_addr != snap.gpu_addr) {
        return false;
    }
    const bool check_writes = !no_tracked_writes;
    if ((check_writes || gpu_changed) && cur_size != 0 && snap.watch_size != 0) {
        if (!snap.single_page) {
            return false;
        }
        const DAddr c_begin = snap.dev_addr;
        if (gpu_changed && may_be_gpu_written(c_begin, snap.watch_size)) {
            return false;
        }
        if (!no_tracked_writes && !clean_since(c_begin, snap.watch_size)) {
            return false;
        }
    }
    return true;
}

/// EDEN_NX2_PORT_CUR_DEL (#158): asks `read` for BufferDeletions after the buffer updates and
/// returns the serial the cache must keep. On, one read answers both the change test and the
/// stored value. Off, the pre-PR path reads again only when the first value differs.
template <typename ReadDeletions>
[[nodiscard]] inline u64 RefreshDeletions(bool cur_del_on, u64 deletions,
                                          ReadDeletions&& read) noexcept {
    if (!cur_del_on) {
        if (read() != deletions) {
            return read();
        }
        return deletions;
    }
    const u64 cur_del = read();
    return cur_del != deletions ? cur_del : deletions;
}

} // namespace VideoCommon::Nx2BackCache
