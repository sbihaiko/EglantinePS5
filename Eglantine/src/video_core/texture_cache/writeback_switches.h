// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

#include "common/common_types.h"
#include "common/settings.h"

namespace VideoCommon::WritebackSwitches {

inline constexpr u64 DuskbloodsNetworkTestProgramId = 0x0400D1D02399A000ULL;
inline constexpr u64 KirbyForgottenLandNs2eProgramId = 0x04004D300C5AE001ULL;
inline constexpr u64 FireEmblemFortunesWeaveProgramId = 0x04007EF01F8AE000ULL;
inline constexpr u64 OcarinaOfTimeProgramId = 0x0400486024DEC000ULL;

/// Titles whose collector and join write-backs and stale-page uploads are on: they sample
/// GPU-written images the collector would drop, which otherwise show recycled host memory
/// (The Duskbloods' rainbow-noise characters, Kirby's garbled loading text, #2422, Fortune's
/// Weave's striped sky and white bloom after menus, #1951). OpenGL gets no write-backs (its
/// staging maps cannot wait for the GPU); Fortune's Weave is off there entirely, stale-page
/// uploads included.
[[nodiscard]] constexpr bool WritebackDefault(u64 program_id, Settings::RendererBackend backend) {
    return program_id == DuskbloodsNetworkTestProgramId ||
           program_id == KirbyForgottenLandNs2eProgramId ||
           (program_id == FireEmblemFortunesWeaveProgramId &&
            backend == Settings::RendererBackend::Vulkan);
}

[[nodiscard]] inline bool WritebackDefault() {
    return WritebackDefault(Settings::GetCurrentProgramID(),
                            Settings::values.renderer_backend.GetValue());
}

[[nodiscard]] inline bool AnyWritebackOn() {
    return WritebackDefault();
}

[[nodiscard]] inline bool UploadStale() {
    return WritebackDefault();
}

/// A stale-page skip gives zeros to an image of its own, not only its layout. Ocarina of Time's
/// post-process targets otherwise keep recycled host memory and wash out after the map (#117).
/// EDEN_NX2_TC_STALE_ZERO: unset is on for Ocarina of Time only, "0" is off, any other value is on
/// for every title.
[[nodiscard]] constexpr bool StaleSkipZero(u64 program_id, const char* env) {
    return env == nullptr ? program_id == OcarinaOfTimeProgramId
                          : !(env[0] == '0' && env[1] == '\0');
}

[[nodiscard]] inline bool StaleSkipZero() {
    static const char* const env = std::getenv("EDEN_NX2_TC_STALE_ZERO");
    return StaleSkipZero(Settings::GetCurrentProgramID(), env);
}

/// A GPU-written image the collector drops without a write-back (BadOverlap on a title whose
/// write-backs are off, such as Ocarina of Time) keeps its contents in guest memory through a
/// collector write-back (#120). Off, the image is dropped as before and its pages marked stale.
/// EDEN_NX2_TC_GPU_DROP_WRITEBACK=1 turns it on; read once at start.
inline std::atomic<bool> g_gpu_drop_writeback{false};

/// The aggressive collector keeps a GPU-written depth image that has no guest copy instead of
/// dropping it (#120). Off, the image is dropped as before; other collector passes keep their
/// behaviour. EDEN_NX2_TC_KEEP_GPU_DEPTH=1 turns it on; read once at start.
inline std::atomic<bool> g_keep_gpu_depth{false};

/// A guest read skips downloading an image whose bytes a newer image at the same address covers
/// in full (#141, Lichii PR 3408). Off, every image is downloaded as before.
/// EDEN_NX2_TC_DOWNLOAD_COVERS=1 turns it on; read once at start.
inline std::atomic<bool> g_download_covers{false};

/// A guest read of part of an image downloads only the rows of the image that hold the read
/// (Lichii PR 3411). Off, every download copies the whole image. EDEN_NX2_TC_DOWNLOAD_BAND=1
/// turns it on; read once at start.
inline std::atomic<bool> g_download_band{false};

inline void ReadSwitch() {
    const char* const drop_value = std::getenv("EDEN_NX2_TC_GPU_DROP_WRITEBACK");
    g_gpu_drop_writeback.store(drop_value != nullptr && drop_value[0] == '1',
                               std::memory_order_relaxed);
    const char* const depth_value = std::getenv("EDEN_NX2_TC_KEEP_GPU_DEPTH");
    g_keep_gpu_depth.store(depth_value != nullptr && depth_value[0] == '1',
                           std::memory_order_relaxed);
    const char* const covers_value = std::getenv("EDEN_NX2_TC_DOWNLOAD_COVERS");
    g_download_covers.store(covers_value != nullptr && covers_value[0] == '1',
                            std::memory_order_relaxed);
    const char* const band_value = std::getenv("EDEN_NX2_TC_DOWNLOAD_BAND");
    g_download_band.store(band_value != nullptr && band_value[0] == '1',
                          std::memory_order_relaxed);
}

[[nodiscard]] inline bool GpuDropWriteback() noexcept {
    return g_gpu_drop_writeback.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool KeepGpuDepth() noexcept {
    return g_keep_gpu_depth.load(std::memory_order_relaxed);
}

/// #197: whether the collector keeps a GPU-written depth image with no guest copy. Ocarina of
/// Time resizes a depth map at one GPU address across frames; older sizes stay as overlapping
/// images with no guest copy and were never collected while every one was kept, so the Vulkan
/// driver memory grew by about 2 GiB in four minutes and ended in VK_ERROR_OUT_OF_DEVICE_MEMORY.
/// Only an image that no newer GPU-written depth image overlaps stays (`superseded` comes from
/// the image's overlapping images, newest creation frame first, then image id).
[[nodiscard]] constexpr bool KeepGpuDepthImage(bool switch_on, bool gpu_modified, bool cpu_modified,
                                               bool gpu_depth, bool superseded) noexcept {
    return switch_on && gpu_modified && !cpu_modified && gpu_depth && !superseded;
}

[[nodiscard]] inline bool SkipCoveredDownloads() noexcept {
    return g_download_covers.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool BandDownloads() noexcept {
    return g_download_band.load(std::memory_order_relaxed);
}

} // namespace VideoCommon::WritebackSwitches
