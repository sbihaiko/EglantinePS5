# Publish dirty world tiles before sparse region teardown (EDEN_NX2_PORT_WORLD_RETIRE)

Port of the sparse-region teardown and dirty-tile publish part of upstream Lichii commit e485163bb3 (PR 3595), tracked by issue #283 under parent #261.

## Switch

`EDEN_NX2_PORT_WORLD_RETIRE=1` turns the port on. It is off by default. The switch is read once when the GPU starts.

## Behavior with the switch on

1. A GPU-only sparse region with mapped pages publishes its dirty tiles before `INx2GpuSession::DestroyRegion` tears it down.
2. Each mapped tile publishes through the GPU thread. The rasterizer flushes the tile's texture cache region before the SMMU unmaps it.
3. A `216` sparse map on the Mario Kart World program maps a GPU-only region through the sparse path, so its tiles can publish. The check for this request is `IsWorldMapStaging`.
4. Unmap and map requests publish the tiles they change, and block-level calls do not publish.

## Behavior with the switch off

Teardown, map and unmap run as before. No tile publishes, and no request takes the world-map staging path.

## Limits

- This port makes no speed claim. Issue #267 decides whether to keep the switch.
- `IsWorldMapStaging` is part of this port because the test "nx2:gpu retires a mapped world writer" needs it. It is gated by the same switch.
