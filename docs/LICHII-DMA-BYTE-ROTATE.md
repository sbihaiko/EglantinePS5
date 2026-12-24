# D24S8 and S8D24 byte-rotate DMA downloads (EDEN_NX2_PORT_DMA_BYTE_ROTATE)

Port of the byte-rotation part of upstream Lichii commit e485163bb3 (PR 3595), tracked by issue #287 under parent #261.

## Switch

`EDEN_NX2_PORT_DMA_BYTE_ROTATE=1` turns the port on. It is off by default. The switch is read once when the GPU starts.

The GPU path also needs `EDEN_PS5_D24S8_GPU_PACK=1`. Without it, the Vulkan path does not pack depth and stencil, so a rotation download falls back to the CPU path.

## Behavior with the switch on

1. The Maxwell DMA engine classifies each image copy's component remap. `RotateRight1` swaps the bytes of a D24S8 word into the S8D24 order. `RotateLeft1` swaps them back.
2. The texture cache accepts a rotation only when the source format matches the rotation. `RotateRight1` takes `D24_UNORM_S8_UINT`. `RotateLeft1` takes `S8_UINT_D24_UNORM`.
3. The Vulkan path packs the rotated layout on the GPU. It passes `stencil_low_override` to the compute pack: `true` for `RotateRight1` and `false` for `RotateLeft1`.
4. The Vulkan path rejects a rotation that it cannot pack. The copy then runs on the CPU path.
5. The GL path rejects every rotation. The copy runs on the CPU path.
6. The CPU path applies the same rotation to the rows of the copy. The row count depends on `EDEN_NX2_PORT_DMA_CPU_ROTATE`, see below. Its bytes equal the GPU path bytes.
7. The write span that `MaxwellDMA::WritesOfLaunch` reports uses the 4-byte element size for a rotation, so the split GPU front covers every byte the copy writes.

## Behavior with the switch off

Rotation copies do not run as rotations. `WritesOfLaunch` reports the same spans as before, and the CPU path copies the bytes without rotating them.

## CPU fallback row count (EDEN_NX2_PORT_DMA_CPU_ROTATE)

`EDEN_NX2_PORT_DMA_CPU_ROTATE=1` changes how many rows the CPU fallback rotates. It is off by default. It has no effect unless `EDEN_NX2_PORT_DMA_BYTE_ROTATE=1` is also set. The switch is read once when the GPU starts.

1. With the switch off, the CPU fallback rotates `line_count` rows. This is the row count of the previous behavior.
2. With the switch on, the CPU fallback rotates `min(line_count, height - origin_y)` rows. These are the rows that the copy writes. Rows past them keep their bytes.
3. In both modes, the rotation touches only the first `width * 4` bytes of each row. The row padding keeps its bytes.

This port makes no speed claim. Issue #267 decides whether to keep the switch, from the baseline in #262.

## Limits

- This port makes no speed claim. Issue #267 decides whether to keep the switch, from the baseline in #262.
- The identity-remap pitch check in the Vulkan rasterizer is unchanged. Only the rotation path passes the buffer pitch in bytes.
- The GPU and CPU byte equality is checked with a model of the compute pack. The test does not run the Vulkan pipeline.
