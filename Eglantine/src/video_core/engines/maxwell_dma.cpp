// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <ranges>
#include "common/algorithm.h"
#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/guest_memory.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/renderer_base.h"
#include "video_core/textures/decoders.h"

namespace Tegra::Engines {

using namespace Texture;

namespace {
// The element bytes of an identity remap (destination component i reads source component i),
// or 0 when the remap is not an identity or its element is not a power of two up to 16 bytes.
u32 IdentityRemapBytes(const MaxwellDMA::RemapConst& remap) {
    const u32 num_dst = remap.num_dst_components_minus_one.Value() + 1;
    if (remap.num_src_components_minus_one.Value() != remap.num_dst_components_minus_one.Value()) {
        return 0;
    }
    for (u32 i = 0; i < num_dst; ++i) {
        if (remap.GetComponent(i) != static_cast<MaxwellDMA::RemapConst::Swizzle>(i)) {
            return 0;
        }
    }
    const u32 bytes = num_dst * (remap.component_size_minus_one.Value() + 1);
    return std::has_single_bit(bytes) && bytes <= 16 ? bytes : 0;
}
} // namespace

std::optional<DMA::RemapKind> MaxwellDMA::RotationOf(const RemapConst& remap) noexcept {
    if (remap.num_src_components_minus_one.Value() != 3 ||
        remap.num_dst_components_minus_one.Value() != 3 ||
        remap.component_size_minus_one.Value() != 0) {
        return std::nullopt;
    }
    using S = RemapConst::Swizzle;
    const std::array<S, 4> dst{remap.dst_x.Value(), remap.dst_y.Value(), remap.dst_z.Value(),
                               remap.dst_w.Value()};
    if (dst == std::array<S, 4>{S::SRC_W, S::SRC_X, S::SRC_Y, S::SRC_Z}) {
        return DMA::RemapKind::RotateRight1;
    }
    if (dst == std::array<S, 4>{S::SRC_Y, S::SRC_Z, S::SRC_W, S::SRC_X}) {
        return DMA::RemapKind::RotateLeft1;
    }
    return std::nullopt;
}

void MaxwellDMA::ApplyRotationRows(std::span<u8> dst, u32 width_pixels, u32 height, u32 pitch,
                                   DMA::RemapKind kind) noexcept {
    const u64 row_bytes = u64{width_pixels} * sizeof(u32);
    if (kind == DMA::RemapKind::Identity || width_pixels == 0 || pitch < row_bytes) {
        return;
    }
    for (u32 y = 0; y < height; ++y) {
        const u64 row_offset = u64{y} * pitch;
        if (row_offset + row_bytes > dst.size()) {
            break;
        }
        u8* row = dst.data() + row_offset;
        for (u32 x = 0; x < width_pixels; ++x) {
            u32 word{};
            std::memcpy(&word, row + u64{x} * sizeof(u32), sizeof(u32));
            word = kind == DMA::RemapKind::RotateRight1 ? std::rotl(word, 8) : std::rotr(word, 8);
            std::memcpy(row + u64{x} * sizeof(u32), &word, sizeof(u32));
        }
    }
}

u32 MaxwellDMA::CpuRotatedRows(u32 line_count, u32 height, u32 origin_y) noexcept {
    const u32 rows_below_origin = origin_y < height ? height - origin_y : 0;
    return (std::min)(line_count, rows_below_origin);
}

MaxwellDMA::MaxwellDMA(MemoryManager& memory_manager_)
    : memory_manager{memory_manager_}
{
    execution_mask.reset();
    execution_mask[offsetof(Regs, launch_dma) / sizeof(u32)] = true;
}

MaxwellDMA::~MaxwellDMA() = default;

void MaxwellDMA::BindRasterizer(VideoCore::RasterizerInterface* rasterizer_) {
    rasterizer = rasterizer_;
}

MaxwellDMA::LaunchWrites MaxwellDMA::WritesOfLaunch(std::span<const u32, RegisterCount> registers) {
    const auto word = [registers](size_t offset) { return registers[offset / sizeof(u32)]; };
    const auto address = [&word](size_t offset) {
        return static_cast<GPUVAddr>(PackedGPUVAddr{word(offset), word(offset + sizeof(u32))});
    };
    // The power of two bytes a swizzling copy moves per element (as the copies compute it).
    const auto bpp_shift = [](auto... values) {
        return Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            static_cast<u32>(values)...);
    };
    LaunchWrites writes{};
    const auto launch = std::bit_cast<LaunchDMA>(word(offsetof(Regs, launch_dma)));
    if (launch.semaphore_type == LaunchDMA::SemaphoreType::RELEASE_ONE_WORD_SEMAPHORE) {
        writes.semaphore = {address(offsetof(Regs, semaphore)), sizeof(u32)};
    } else if (launch.semaphore_type == LaunchDMA::SemaphoreType::RELEASE_FOUR_WORD_SEMAPHORE) {
        writes.semaphore = {address(offsetof(Regs, semaphore)), 4 * sizeof(u32)};
    }
    const GPUVAddr in = address(offsetof(Regs, offset_in));
    const GPUVAddr out = address(offsetof(Regs, offset_out));
    const s32 pitch_out = static_cast<s32>(word(offsetof(Regs, pitch_out)));
    const u32 length = word(offsetof(Regs, line_length_in));
    const u32 lines = word(offsetof(Regs, line_count));
    RemapConst remap;
    std::memcpy(&remap, &registers[offsetof(Regs, remap_const) / sizeof(u32)], sizeof(remap));
    DMA::Parameters dst;
    std::memcpy(&dst, &registers[offsetof(Regs, dst_params) / sizeof(u32)], sizeof(dst));
    DMA::Parameters src;
    std::memcpy(&src, &registers[offsetof(Regs, src_params) / sizeof(u32)], sizeof(src));
    const bool remapping = launch.remap_enable != 0;
    const u32 base_bpp = !remapping ? 1U
                                    : (remap.num_dst_components_minus_one + 1) *
                                          (remap.component_size_minus_one + 1);
    const u32 identity_bytes = remapping ? IdentityRemapBytes(remap) : 0;
    u64 element_bytes =
        VideoCore::PortSwitches::DmaIdentityRemap() && identity_bytes != 0 ? identity_bytes : 1U;
    if (remapping && VideoCore::PortSwitches::DmaByteRotate() && RotationOf(remap)) {
        element_bytes = 4U;
    }
    if (launch.multi_line_enable) {
        const bool src_pitch = launch.src_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        const bool dst_pitch = launch.dst_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        if (!dst_pitch) {
            // Swizzled into the destination surface (CopyBlockLinearToBlockLinear,
            // CopyPitchToBlockLinear, or the texture cache's BufferToImage).
            u32 shift = 0;
            if (!remapping) {
                shift = src_pitch ? bpp_shift(dst.width, length, dst.origin.x.Value(), out)
                                  : bpp_shift(src.width, dst.width, length, src.origin.x.Value(),
                                              dst.origin.x.Value(), in, out);
            }
            writes.destination = {out, CalculateSize(true, base_bpp << shift, dst.width >> shift,
                                                     dst.height, dst.depth, dst.block_size.height,
                                                     dst.block_size.depth)};
        } else if (!src_pitch) {
            // Lines the pitch apart (CopyBlockLinearToPitch, or the cache's ImageToBuffer).
            const u64 pitch = static_cast<u64>(std::abs(s64{pitch_out}));
            const u64 bytes_per_pixel =
                VideoCore::PortSwitches::DmaPartialFlush() ? base_bpp : element_bytes;
            writes.destination = {out, (std::max)(pitch, u64{length} * bytes_per_pixel) * lines};
        } else if (lines != 0 && length != 0) {
            // Lines from the first to the last, whichever way the pitch goes.
            const s64 last = s64{lines - 1} * pitch_out;
            const u64 span = static_cast<u64>(last < 0 ? -last : last);
            writes.destination = {last < 0 ? out - span : out, span + length};
        }
    } else if (length != 0) {
        if (remapping && remap.dst_x == RemapConst::Swizzle::CONST_A) {
            // A fill: BufferClear counts words, the guest memory write takes length components.
            writes.destination = {out, u64{length} * sizeof(u32)};
        } else {
            // A copy; with a block linear page kind on either side, in 16-byte pieces swizzled
            // within their 512-byte blocks.
            const GPUVAddr begin = out & ~GPUVAddr{0x1ff};
            const GPUVAddr end = Common::AlignUp(out + length, GPUVAddr{0x200});
            writes.destination = {begin, end - begin};
        }
    }
    return writes;
}

void MaxwellDMA::ConsumeSinkImpl(Core::System& system) {
    for (auto [method, value] : method_sink) {
        regs.reg_array[method] = value;
    }
    method_sink.clear();
}

void MaxwellDMA::CallMethod(Core::System& system, u32 method, u32 method_argument, bool is_last_call) {
    if (method >= NUM_REGS) {
        // Ampere copy (Switch 2) can use methods past this register file; don't write past it.
        LOG_DEBUG(HW_GPU, "Ignoring MaxwellDMA method {:#x} past the register file", method);
        return;
    }

    regs.reg_array[method] = method_argument;

    if (method == offsetof(Regs, launch_dma) / sizeof(u32)) {
        Launch();
    }
}

void MaxwellDMA::CallMultiMethod(Core::System& system, u32 method, const u32* base_start, u32 amount, u32 methods_pending) {
    for (u32 i = 0; i < amount; ++i) {
        CallMethod(system, method, base_start[i], methods_pending - i <= 1);
    }
}

void MaxwellDMA::Launch() {
    LOG_TRACE(Render_OpenGL, "DMA copy {:#x} -> {:#x}", static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out));
    // EDEN_NX2_TRACE_DST=<hex>: also log copies writing within 32 MiB above that GPU address.
    static const u64 trace_destination = [] {
        const char* value = std::getenv("EDEN_NX2_TRACE_DST");
        return value != nullptr ? std::strtoull(value, nullptr, 16) : 0ULL;
    }();
    if (trace_destination != 0 && GPUVAddr(regs.offset_out) >= trace_destination &&
        GPUVAddr(regs.offset_out) < trace_destination + (32ULL << 20)) {
        static u32 traced_destination{};
        if (traced_destination++ < 40) {
            LOG_INFO(HW_GPU,
                     "nx2 DMA to traced dst: {:#x} -> {:#x} lines={} length={} pitch in={:#x} "
                     "out={:#x} launch={:#x} src_layout={} dst_layout={}",
                     static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out),
                     regs.line_count, regs.line_length_in, regs.pitch_in, regs.pitch_out,
                     regs.reg_array[0xc0], regs.launch_dma.src_memory_layout.Value() == LaunchDMA::MemoryLayout::PITCH ? "pitch" : "block",
                     regs.launch_dma.dst_memory_layout.Value() == LaunchDMA::MemoryLayout::PITCH ? "pitch" : "block");
        }
    }
    if (static const bool trace = std::getenv("EDEN_NX2_RT_TRACE") != nullptr; trace) {
        static u32 traced{};
        if (traced++ < 64) {
            LOG_INFO(HW_GPU, "nx2 DMA {:#x} -> {:#x} lines={} length={} launch={:#x}",
                     static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out),
                     regs.line_count, regs.line_length_in, regs.reg_array[0xc0]);
        }
    }

    // TODO(Subv): Perform more research and implement all features of this engine.
    const LaunchDMA& launch = regs.launch_dma;
    ASSERT(launch.interrupt_type == LaunchDMA::InterruptType::NONE);

    if (launch.multi_line_enable) {
        const bool is_src_pitch = launch.src_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        const bool is_dst_pitch = launch.dst_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        memory_manager.FlushCaching();
        if (!is_src_pitch && !is_dst_pitch) {
            // If both the source and the destination are in block layout, assert.
            CopyBlockLinearToBlockLinear();
            ReleaseSemaphore();
            return;
        }

        if (is_src_pitch && is_dst_pitch) {
            for (u32 line = 0; line < regs.line_count; ++line) {
                const GPUVAddr source_line =
                    regs.offset_in + static_cast<size_t>(line) * regs.pitch_in;
                const GPUVAddr dest_line =
                    regs.offset_out + static_cast<size_t>(line) * regs.pitch_out;
                memory_manager.CopyBlock(dest_line, source_line, regs.line_length_in);
            }
        } else {
            if (!is_src_pitch && is_dst_pitch) {
                CopyBlockLinearToPitch();
            } else {
                CopyPitchToBlockLinear();
            }
        }
    } else {
        // TODO: allow multisized components.
        auto& accelerate = rasterizer->AccessAccelerateDMA();
        const bool is_const_a_dst = regs.remap_const.dst_x == RemapConst::Swizzle::CONST_A;
        if (regs.launch_dma.remap_enable != 0 && is_const_a_dst) {
            const u32 component_size = regs.remap_const.component_size_minus_one + 1;
            ASSERT(component_size == 1 || component_size == 2 || component_size == 4);
            if (component_size == 4) {
                accelerate.BufferClear(regs.offset_out, regs.line_length_in, regs.remap_const.remap_consta_value);
            }
            read_buffer.resize_destructive(regs.line_length_in * sizeof(u32));
            std::ranges::fill(std::span<u32>(reinterpret_cast<u32*>(read_buffer.data()), regs.line_length_in), regs.remap_const.remap_consta_value);
            memory_manager.WriteBlockUnsafe(regs.offset_out, reinterpret_cast<u8*>(read_buffer.data()), static_cast<size_t>(regs.line_length_in) * component_size);
        } else {
            memory_manager.FlushCaching();
            const auto convert_linear_2_blocklinear_addr = [](u64 address) {
                return (address & ~0x1f0ULL) | ((address & 0x40) >> 2) | ((address & 0x10) << 1) |
                       ((address & 0x180) >> 1) | ((address & 0x20) << 3);
            };
            const auto src_kind = memory_manager.GetPageKind(regs.offset_in);
            const auto dst_kind = memory_manager.GetPageKind(regs.offset_out);
            const bool is_src_pitch = IsPitchKind(src_kind);
            const bool is_dst_pitch = IsPitchKind(dst_kind);
            if (!is_src_pitch && is_dst_pitch) {
                UNIMPLEMENTED_IF(regs.line_length_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_out % 16 != 0);
                read_buffer.resize_destructive(16);
                for (u32 offset = 0; offset < regs.line_length_in; offset += 16) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager,
                                         convert_linear_2_blocklinear_addr(regs.offset_in + offset),
                                         16, &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(regs.offset_out + offset, 16);
                }
            } else if (is_src_pitch && !is_dst_pitch) {
                UNIMPLEMENTED_IF(regs.line_length_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_out % 16 != 0);
                read_buffer.resize_destructive(16);
                for (u32 offset = 0; offset < regs.line_length_in; offset += 16) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager, regs.offset_in + offset, 16, &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(
                        convert_linear_2_blocklinear_addr(regs.offset_out + offset), 16);
                }
            } else {
                if (!accelerate.BufferCopy(regs.offset_in, regs.offset_out, regs.line_length_in)) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager, regs.offset_in, regs.line_length_in,
                                         &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(regs.offset_out, regs.line_length_in);
                }
            }
        }
    }

    ReleaseSemaphore();
}

void MaxwellDMA::CopyBlockLinearToPitch() {
   

    const bool is_remapping = regs.launch_dma.remap_enable != 0;
    const u32 identity_bytes = is_remapping ? IdentityRemapBytes(regs.remap_const) : 1U;
    const std::optional<DMA::RemapKind> rotation =
        is_remapping && VideoCore::PortSwitches::DmaByteRotate()
            ? RotationOf(regs.remap_const)
            : std::nullopt;
    u32 accelerated_bpp =
        VideoCore::PortSwitches::DmaIdentityRemap() && identity_bytes != 0 ? identity_bytes : 1U;
    if (rotation) {
        accelerated_bpp = 4U;
    }
    DMA::ImageOperand src_operand;
    src_operand.bytes_per_pixel = accelerated_bpp;
    src_operand.params = regs.src_params;
    src_operand.address = regs.offset_in;
    src_operand.identity_remap = identity_bytes != 0;
    src_operand.remap = rotation.value_or(DMA::RemapKind::Identity);

    DMA::BufferOperand dst_operand;
    dst_operand.pitch = static_cast<u32>(std::abs(regs.pitch_out));
    dst_operand.width = regs.line_length_in;
    dst_operand.height = regs.line_count;
    dst_operand.address = regs.offset_out;
    DMA::ImageCopy copy_info{};
    copy_info.length_x = regs.line_length_in;
    copy_info.length_y = regs.line_count;
    auto& accelerate = rasterizer->AccessAccelerateDMA();
    if (accelerate.ImageToBuffer(copy_info, src_operand, dst_operand)) {
        return;
    }

    UNIMPLEMENTED_IF(regs.src_params.block_size.width != 0);
    UNIMPLEMENTED_IF(regs.src_params.block_size.depth != 0);
    UNIMPLEMENTED_IF(regs.src_params.block_size.depth == 0 && regs.src_params.depth != 1);

    // Deswizzle the input and copy it over.
    const DMA::Parameters& src_params = regs.src_params;

    const u32 num_remap_components = regs.remap_const.num_dst_components_minus_one + 1;
    const u32 remap_components_size = regs.remap_const.component_size_minus_one + 1;

    const u32 base_bpp = !is_remapping ? 1U : num_remap_components * remap_components_size;

    u32 width = src_params.width;
    u32 x_elements = regs.line_length_in;
    u32 x_offset = src_params.origin.x;
    u32 bpp_shift = 0U;
    if (!is_remapping) {
        bpp_shift = Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            width, x_elements, x_offset, static_cast<u32>(regs.offset_in));
        width >>= bpp_shift;
        x_elements >>= bpp_shift;
        x_offset >>= bpp_shift;
    }

    const u32 bytes_per_pixel = base_bpp << bpp_shift;
    const u32 height = src_params.height;
    const u32 depth = src_params.depth;
    const u32 block_height = src_params.block_size.height;
    const u32 block_depth = src_params.block_size.depth;
    const size_t src_size =
        CalculateSize(true, bytes_per_pixel, width, height, depth, block_height, block_depth);

    const size_t dst_size = dst_operand.pitch * regs.line_count;

    // Before the read below, which can flush a GPU-written image and clear what this checks.
    const bool src_native = NativeTilingAt(src_operand.address, src_size);
    Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> tmp_read_buffer(
        memory_manager, src_operand.address, src_size, &read_buffer);
    Tegra::Memory::GpuGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::UnsafeReadCachedWrite>
        tmp_write_buffer(memory_manager, dst_operand.address, dst_size, &write_buffer);

    UnswizzleSubrect(tmp_write_buffer, tmp_read_buffer, bytes_per_pixel, width, height, depth,
                     x_offset, src_params.origin.y, x_elements, regs.line_count, block_height,
                     block_depth, dst_operand.pitch, src_native);
    if (rotation) {
        const u32 rotated_rows = VideoCore::PortSwitches::DmaCpuRotate()
                                     ? CpuRotatedRows(regs.line_count, height, src_params.origin.y)
                                     : regs.line_count;
        ApplyRotationRows(tmp_write_buffer, x_elements, rotated_rows, dst_operand.pitch, *rotation);
    }
}

bool MaxwellDMA::NativeTilingAt(GPUVAddr address, size_t size) {
    // EDEN_NX2_PORT_NATIVE_LAYOUT unset: the base order, without the texture cache query.
    if (!VideoCore::PortSwitches::NativeLayout()) {
        return memory_manager.UsesNativeTiling();
    }
    // An image the texture cache reads in the Maxwell GOB order (TotK's movie textures, which
    // the game fills with pitch-to-block copies each frame) is written in that order too, and so
    // is memory no image covers yet in a title whose hinted textures all take that order.
    return memory_manager.UsesNativeTiling() &&
           !rasterizer->AccessAccelerateDMA().UsesMaxwellGobLayout(address, size);
}

void MaxwellDMA::CopyPitchToBlockLinear() {
    UNIMPLEMENTED_IF_MSG(regs.dst_params.block_size.width != 0, "Block width is not one");
    UNIMPLEMENTED_IF(regs.dst_params.layer != 0);

    const bool is_remapping = regs.launch_dma.remap_enable != 0;
    const u32 num_remap_components = regs.remap_const.num_dst_components_minus_one + 1;
    const u32 remap_components_size = regs.remap_const.component_size_minus_one + 1;

    const u32 identity_bytes = is_remapping ? IdentityRemapBytes(regs.remap_const) : 1U;
    const u32 accelerated_bpp =
        VideoCore::PortSwitches::DmaIdentityRemap() && identity_bytes != 0 ? identity_bytes : 1U;
    DMA::ImageOperand dst_operand;
    dst_operand.bytes_per_pixel = accelerated_bpp;
    dst_operand.identity_remap = identity_bytes != 0;
    dst_operand.params = regs.dst_params;
    dst_operand.address = regs.offset_out;
    DMA::BufferOperand src_operand;
    src_operand.pitch = regs.pitch_in;
    src_operand.width = regs.line_length_in;
    src_operand.height = regs.line_count;
    src_operand.address = regs.offset_in;
    DMA::ImageCopy copy_info{};
    copy_info.length_x = regs.line_length_in;
    copy_info.length_y = regs.line_count;
    auto& accelerate = rasterizer->AccessAccelerateDMA();
    if (accelerate.BufferToImage(copy_info, src_operand, dst_operand)) {
        return;
    }

    const auto& dst_params = regs.dst_params;

    const u32 base_bpp = !is_remapping ? 1U : num_remap_components * remap_components_size;

    u32 width = dst_params.width;
    u32 x_elements = regs.line_length_in;
    u32 x_offset = dst_params.origin.x;
    u32 bpp_shift = 0U;
    if (!is_remapping) {
        bpp_shift = Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            width, x_elements, x_offset, static_cast<u32>(regs.offset_out));
        width >>= bpp_shift;
        x_elements >>= bpp_shift;
        x_offset >>= bpp_shift;
    }

    const u32 bytes_per_pixel = base_bpp << bpp_shift;
    const u32 height = dst_params.height;
    const u32 depth = dst_params.depth;
    const u32 block_height = dst_params.block_size.height;
    const u32 block_depth = dst_params.block_size.depth;
    const size_t dst_size =
        CalculateSize(true, bytes_per_pixel, width, height, depth, block_height, block_depth);
    const size_t src_size = static_cast<size_t>(regs.pitch_in) * regs.line_count;

    GPUVAddr src_addr = regs.offset_in;
    GPUVAddr dst_addr = regs.offset_out;
    const bool dst_native = NativeTilingAt(dst_addr, dst_size);
    const bool covers_full_surface = x_offset == 0 && dst_params.origin.y == 0 &&
                                     x_elements >= width && regs.line_count >= height && depth <= 1;
    {
        Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead>
            tmp_read_buffer(memory_manager, src_addr, src_size, &read_buffer);
        if (covers_full_surface || !VideoCore::PortSwitches::DmaPartialFlush()) {
            Tegra::Memory::GpuGuestMemoryScoped<
                u8, Tegra::Memory::GuestMemoryFlags::UnsafeReadCachedWrite>
                tmp_write_buffer(memory_manager, dst_addr, dst_size, &write_buffer);

            //  If the input is linear and the output is tiled, swizzle the input and copy it over.
            SwizzleSubrect(tmp_write_buffer, tmp_read_buffer, bytes_per_pixel, width, height, depth,
                           x_offset, dst_params.origin.y, x_elements, regs.line_count, block_height,
                           block_depth, regs.pitch_in, dst_native);
        } else {
            Tegra::Memory::GpuGuestMemoryScoped<
                u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                tmp_write_buffer(memory_manager, dst_addr, dst_size, &write_buffer);
            SwizzleSubrect(tmp_write_buffer, tmp_read_buffer, bytes_per_pixel, width, height, depth,
                           x_offset, dst_params.origin.y, x_elements, regs.line_count, block_height,
                           block_depth, regs.pitch_in, dst_native);
        }
    }
    if (dst_native) {
        memory_manager.FlushCaching();
        rasterizer->AccessAccelerateDMA().MarkNativeLayout(dst_addr, dst_size);
    }
}

void MaxwellDMA::CopyBlockLinearToBlockLinear() {
    UNIMPLEMENTED_IF(regs.src_params.block_size.width != 0);

    const bool is_remapping = regs.launch_dma.remap_enable != 0;

    // Deswizzle the input and copy it over.
    const DMA::Parameters& src = regs.src_params;
    const DMA::Parameters& dst = regs.dst_params;

    const u32 num_remap_components = regs.remap_const.num_dst_components_minus_one + 1;
    const u32 remap_components_size = regs.remap_const.component_size_minus_one + 1;

    const u32 base_bpp = !is_remapping ? 1U : num_remap_components * remap_components_size;

    u32 src_width = src.width;
    u32 dst_width = dst.width;
    u32 x_elements = regs.line_length_in;
    u32 src_x_offset = src.origin.x;
    u32 dst_x_offset = dst.origin.x;
    u32 bpp_shift = 0U;
    if (!is_remapping) {
        bpp_shift = Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            src_width, dst_width, x_elements, src_x_offset, dst_x_offset,
            static_cast<u32>(regs.offset_in), static_cast<u32>(regs.offset_out));
        src_width >>= bpp_shift;
        dst_width >>= bpp_shift;
        x_elements >>= bpp_shift;
        src_x_offset >>= bpp_shift;
        dst_x_offset >>= bpp_shift;
    }

    const u32 bytes_per_pixel = base_bpp << bpp_shift;
    const size_t src_size = CalculateSize(true, bytes_per_pixel, src_width, src.height, src.depth,
                                          src.block_size.height, src.block_size.depth);
    const size_t dst_size = CalculateSize(true, bytes_per_pixel, dst_width, dst.height, dst.depth,
                                          dst.block_size.height, dst.block_size.depth);

    const u32 pitch = x_elements * bytes_per_pixel;
    const size_t mid_buffer_size = pitch * regs.line_count;

    intermediate_buffer.resize_destructive(mid_buffer_size);

    // Before the views below, which can flush GPU-written images and clear what this checks.
    const bool src_native = NativeTilingAt(regs.offset_in, src_size);
    const bool dst_native = NativeTilingAt(regs.offset_out, dst_size);
    {
        Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead>
            tmp_read_buffer(memory_manager, regs.offset_in, src_size, &read_buffer);
        Tegra::Memory::GpuGuestMemoryScoped<u8,
                                            Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
            tmp_write_buffer(memory_manager, regs.offset_out, dst_size, &write_buffer);

        UnswizzleSubrect(intermediate_buffer, tmp_read_buffer, bytes_per_pixel, src_width,
                         src.height, src.depth, src_x_offset, src.origin.y, x_elements,
                         regs.line_count, src.block_size.height, src.block_size.depth, pitch,
                         src_native);

        SwizzleSubrect(tmp_write_buffer, intermediate_buffer, bytes_per_pixel, dst_width, dst.height,
                       dst.depth, dst_x_offset, dst.origin.y, x_elements, regs.line_count,
                       dst.block_size.height, dst.block_size.depth, pitch, dst_native);
    }
    if (dst_native) {
        memory_manager.FlushCaching();
        rasterizer->AccessAccelerateDMA().MarkNativeLayout(regs.offset_out, dst_size);
    }
}

void MaxwellDMA::ReleaseSemaphore() {
    const auto type = regs.launch_dma.semaphore_type;
    const GPUVAddr address = regs.semaphore.address;
    const u32 payload = regs.semaphore.payload;
    VideoCommon::QueryPropertiesFlags flags{VideoCommon::QueryPropertiesFlags::IsAFence};
    switch (type) {
    case LaunchDMA::SemaphoreType::NONE:
        break;
    case LaunchDMA::SemaphoreType::RELEASE_ONE_WORD_SEMAPHORE: {
        rasterizer->Query(address, VideoCommon::QueryType::Payload, flags, payload, 0);
        break;
    }
    case LaunchDMA::SemaphoreType::RELEASE_FOUR_WORD_SEMAPHORE: {
        rasterizer->Query(address, VideoCommon::QueryType::Payload,
                          flags | VideoCommon::QueryPropertiesFlags::HasTimeout, payload, 0);
        break;
    }
    default:
        ASSERT_MSG(false, "Unknown semaphore type: {}", static_cast<u32>(type.Value()));
        break;
    }
}

} // namespace Tegra::Engines
