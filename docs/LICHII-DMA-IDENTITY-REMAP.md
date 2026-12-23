# Identity-remap DMA image copies (EDEN_NX2_PORT_DMA_IDENTITY_REMAP)

Port of the identity-remap part of upstream Lichii commit e485163bb3 (PR 3595), tracked by issue #286 under parent #261.

## Switch

`EDEN_NX2_PORT_DMA_IDENTITY_REMAP=1` turns the port on. It is off by default. The switch is read once when the GPU starts.

## Behavior with the switch on

1. The Maxwell DMA engine classifies each image copy's component remap.
2. An identity remap (destination component `i` reads source component `i`) moves its element bytes per pixel: 1, 2, 4, 8 or 16 bytes. The accelerated GPU path takes that element size.
3. A remap that is not an identity, or whose element size is not 1, 2, 4, 8 or 16 bytes, is not accelerated. The GL and Vulkan paths return without copying, and the CPU path runs.
4. The texture cache accepts the copy only when the image block size matches the element size, the format is not depth or stencil, and the copy stays inside the mip level.
5. The write span that `MaxwellDMA::WritesOfLaunch` reports for a pitch destination uses the element size, so the split GPU front covers every byte the copy writes.

## Behavior with the switch off

Every image copy moves one byte per pixel, as before. `WritesOfLaunch` reports the same spans as before.

## Limits

- This port makes no speed claim. Issue #267 decides whether to keep the switch, from the baseline in #262.
- The non-identity span in `WritesOfLaunch` keeps the previous size. A later change can widen it.
