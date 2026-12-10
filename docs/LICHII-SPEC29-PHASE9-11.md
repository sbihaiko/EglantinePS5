# SPEC 29: the Phase 9 to 11 port

Port of Lichii's follower prerequisites into this core, for #44 and Refs #29. The source is
`zortos293/Lichii`, branch `nx2`, at the commits named below. The objects were already in this
repository's object database from the survey of
[docs/LICHII-B29-PIN-2026-12-10.md](LICHII-B29-PIN-2026-12-10.md), so no fetch was needed.

## Inventory

The three commits landed in Lichii's landing order, and they land here in the same order. The range
`26c26cb49b^..c96f32983a` holds exactly these three non-merge commits.

| Order | Lichii commit | Phase | What it does | State here |
|---|---|---|---|---|
| 1 | `26c26cb49b` | 9 | unlends points and collision passes, fills the GPURender ring in place, adds a constant-buffer page cache and a clean-invalidation cache | partly present before the port (69 of 218 added lines); ported as `b0c36fa7bf` |
| 2 | `86d2f62624` | 10 | GPUBack hot paths, zero-init emplacement, a wider owed-word filter and a read-download fence skip | partly present before the port (43 of 166 added lines); ported as `c76275b880` |
| 3 | `c96f32983a` | 11 | unlends `FlushRegionForRead` and early downloads, adds a dynamic-aware pipeline key mask and tracks engine writes | partly present before the port (135 of 461 added lines); ported as `1c25d22c68` |

No Phase 9 to 11 commit was already fully in the core, so the port leaves none of the three out.
The line shares above come from the check in docs/LICHII-B29-PIN-2026-12-10.md.

## Left out

- `4d486ff1e5` (a `seq_cst` store in `nx2_render_follower.h`) and `bacd3eeb4b` (a revert of the
  Channel home screen) are already in the core, from the same survey window. They are left out.
  Our tree has no `Eglantine/src/lichii/channel`, so it already holds the reverted state.
- Phase 12 to 14 (`f27b5c44e1`, `91f2160c85`, `11b248d0a4`) and the fast paths after them are out
  of scope for this ticket.
- Phase 10 leaves out the bound constant-buffer slot MRU. Our core holds one slot, not an array.

## Adaptations

- Phase 9. Our core lacks the later draw refinements that Lichii's commit builds on (uniform delta
  capture and vertex-buffer tracking), so the in-place fill keeps our base's calls. The port adds
  the page-filter generation counter, the switch header, and the read in `VideoCore::CreateGPU`.
- Phase 10. The owed-word overlap filter gains an inline bounds check, a flat scan and a
  single-page bloom filter. The clean-invalidation cache grows to 8 pages.
- Phase 11. Our tree lacks the direct list-page copy path and the render-sync flag. The port adds
  `RecordListPageCopiesDirect` and `SubmitUnlentHostRead` to the Vulkan buffer cache runtime, and
  `SyncRequest` to the GPU sync queue. The follow-up commits `eae6c1d89e` (host toolchain) and
  `f4655c3984` (`GetPointer`) repair the build.

## Switches and behavior

- `EDEN_NX2_PORT_PHASE9`, `EDEN_NX2_PORT_PHASE10` and `EDEN_NX2_PORT_PHASE11` guard the three
  phases. Each switch is off by default.
- `VideoCore::PortSwitches::ReadSwitch` reads the three switches once, in `VideoCore::CreateGPU`.
- No existing follower switch changes its default. No log line is renamed, removed or reordered.
  The on-disk format of the swap store does not change.
- With the three switches off, the follower takes the paths it took before this port.

## Proof

- `tools/check-gpu-sync-stop.py` follows the `SyncRequest` shape that Phase 11 gives the queue.
- The gate runs on the branch tip. The status comment on #44 holds its last line.
- The Ocarina of Time, Mario Kart World and Donkey Kong Bananza runs, with screenshots and the
  device-memory peak, need the console. They wait for the owner.
