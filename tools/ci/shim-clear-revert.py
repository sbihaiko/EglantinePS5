#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Give the reverted ClearColor the slot argument the #52 clear cases pass.

The vulkan-device-tests job (issue #62) reverts the three #52 fix commits' renderer hunks and
then runs vk_framebuffer_clear against that tree: the cases must fail. The cases stay at HEAD, so
they call ClearColor with the guest slot the fix added. The reverted function takes no slot; this
script adds the argument and drops it, so the old clear runs unchanged. Run it after the reverts.

  tools/ci/shim-clear-revert.py
"""
import pathlib
import sys

EDITS = [
    (
        "Eglantine/src/video_core/renderer_vulkan/blit_image.h",
        """    void ClearColor(const Framebuffer* dst_framebuffer, u8 color_mask,
                    const std::array<f32, 4>& clear_color, const Region2D& dst_region);""",
        """    void ClearColor(const Framebuffer* dst_framebuffer, u32 color_slot, u8 color_mask,
                    const std::array<f32, 4>& clear_color, const Region2D& dst_region);""",
    ),
    (
        "Eglantine/src/video_core/renderer_vulkan/blit_image.cpp",
        """void BlitImageHelper::ClearColor(const Framebuffer* dst_framebuffer, u8 color_mask,
                                 const std::array<f32, 4>& clear_color,
                                 const Region2D& dst_region) {""",
        """void BlitImageHelper::ClearColor(const Framebuffer* dst_framebuffer, u32 color_slot,
                                 u8 color_mask, const std::array<f32, 4>& clear_color,
                                 const Region2D& dst_region) {
    (void)color_slot; // The reverted clear names no slot: its fix is absent.""",
    ),
    (
        "Eglantine/src/video_core/renderer_vulkan/vk_rasterizer.cpp",
        "blit_image.ClearColor(framebuffer, color_mask, regs.clear_color, dst_region);",
        "blit_image.ClearColor(framebuffer, u32(regs.clear_surface.RT), color_mask,\n"
        "                              regs.clear_color, dst_region);",
    ),
]


def main():
    for path, old, new in EDITS:
        target = pathlib.Path(path)
        text = target.read_text()
        if text.count(old) != 1:
            sys.exit(f"{path}: the reverted source does not hold the expected text once")
        target.write_text(text.replace(old, new))


if __name__ == "__main__":
    main()
