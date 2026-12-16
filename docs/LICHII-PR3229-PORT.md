# Lichii PR 3229 port (SPEC 29, #157)

Source: zortos293/Lichii commit `53e049bf50` (PR 3229), with its CI fix `cf46367f37` (PR 3230).

## Ported

| Identifier or part | Commit | Switch |
| --- | --- | --- |
| `ExternalCpuDirtySerial`, `TrackedWriteSerial`, `NoteExternalCpuWrite`, `CleanSince`, tracked write ring | `04dc864463` | `EDEN_NX2_PORT_WRITE_SERIAL` |
| `BufferCache` forwards of the serials and `CleanSince` | `88285f61f8` | `EDEN_NX2_PORT_WRITE_SERIAL` |
| Serial queries read 0 and the ring stays empty when off | `0f686ad155` | `EDEN_NX2_PORT_WRITE_SERIAL` |

The switch is read once when a memory tracker is built. Off, `CleanSince` answers false, and both serial queries read 0.

## Left out

| Hunk | Reason |
| --- | --- |
| `MarkPageDirty`, `SMALL_DIRTY_PAGES`, `NoteUncheckedInto`, `IndexUsageMemo`, `index_touch`, `MarkUsageSlow` | Depend on `usage_tracker.h`. Lichii's header diverges from Eglantine's pre-image (`RECENT_SLOTS` 16 against 8, `set_begin` and `full2`). Not redesigned. |
| Bind memo: `BindMemo*`, `bind_memo`, `storage_bind_memo`, `uniform_bind_memo` | Depend on `range_owes` and `native_uploaded_full`, which Eglantine lacks. Not small. |
| `LookupGpuPageDevice` 512-entry TLB, `SetLastGraphicsStoragePipeline` | Depend on the bind memo. |
| `AllGraphicsStorageCleanSince`, `DeviceWriteSerial`, `GpuDirtySerial`, `gpu_dirty_serial` bumps, `Nx2HasOwed` | Need the GPU modified paths and `DeviceWriteSerial`, which the port has not added. |
| `MarkManagersDirty`, `MarkManagersDirtyTracked` | Eglantine's tracker has no such functions. |
| `DrawGeneration`, `draw_generation`, `BackCache`, `BackCacheCbuf`, `back_cache`, `ConfigureBack` delta argument | Need the fast-draw delta. Not ported in this part. |
| `unresolved_uniform_buffers` | Depends on the bind memo. |

## Still left

`BindMemo`, `BackCache`, `BackCacheCbuf`, `AllGraphicsStorageCleanSince`, `DeviceWriteSerial`, `DrawGeneration`, `IndexUsageMemo`, `LookupGpuPageDevice`, `MarkPageDirty`, `MarkUsageSlow`, `Nx2HasOwed`, `NoteUncheckedInto`, `SMALL_DIRTY_PAGES`, `SetLastGraphicsStoragePipeline`, `back_cache`, `bind_memo`, `storage_bind_memo`, `uniform_bind_memo`, `draw_generation`, `index_touch`, `unresolved_uniform_buffers`.

Earlier ports (`EDEN_NX2_PORT_WRITTEN_WORDS`, `EDEN_NX2_PORT_SETTLED_RAN`, `EDEN_NX2_PORT_BACK_RELOAD`) were not checked hunk by hunk in this part.

## Tests

`Eglantine/src/tests/video_core/nx2_port_write_serial.cpp` covers the switch-off path, the switch-on path for tracked and CPU writes, and the 64-write ring. The `BufferCache` forwards have no host test: `BufferCache` is not built by any host test target. The forwards rely on the tracker tests and the CI gate for compilation.
