# Partial pitch-to-block DMA flush (EDEN_NX2_PORT_DMA_PARTIAL_FLUSH)

Port of the partial pitch-to-block part of upstream Lichii commit e485163bb3 (PR 3595), tracked by issue #289 under parent #261.

## Switch

`EDEN_NX2_PORT_DMA_PARTIAL_FLUSH=1` turns the port on. It is off by default. The switch is read once when the GPU starts.

## Behavior with the switch on

1. `MaxwellDMA::CopyPitchToBlockLinear` reads the destination through `SafeReadCachedWrite` when the copy does not cover the full surface. The copy covers the full surface when it starts at column 0 and row 0, spans the full width and height, and has one depth slice. The read flushes the GPU-modified texels in the destination before the swizzle writes over them.
2. A copy that covers the full surface keeps `UnsafeReadCachedWrite`, as before.
3. `MaxwellDMA::WritesOfLaunch` sizes a pitch destination span by the base bytes per pixel. The base bytes per pixel is the component count times the component size of the remap, or 1 without a remap.

## Behavior with the switch off

`CopyPitchToBlockLinear` writes every destination with `UnsafeReadCachedWrite`, and `WritesOfLaunch` sizes the pitch span by the identity element bytes, as before.

## Limits

- This port makes no speed claim. Issue #267 decides whether to keep the switch, from the baseline in #262.
