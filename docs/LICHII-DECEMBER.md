# Lichii's December work: what is left to take

Mining report, 8 December 2026. The source is [zortos293/Lichii](https://github.com/zortos293/Lichii),
branch `nx2`: 804 commits since 2026-11-15. The target is this fork's core, Eglantine `nx2` at the
revision of 7 December (`b29`), in `Eglantine/`.

## How the check was made

For every commit of interest, the patch was fetched from GitHub and its added and removed lines
were matched against the source trees of this fork's core. A patch whose added lines are all in the
core is already applied. A patch whose removed lines are all in the core is not applied. Code that
exists only on Lichii's side (DLSS, macOS, the QML front end) has no match in either direction, and
the report leaves it out.

The two forks share most of their history: Lichii is a PS5 port of the same Eden code as
Eglantine, and both take the `nx2` work of zortos293. So the default expectation is that a Lichii
commit is already in the core, and the report only lists what is not.

## Already in the core

These were checked and are present:

| Lichii commit | What it does |
|---|---|
| `19a247b517` (#1890) | does not scale an image past the device's limits (OoT Castle Town device loss on AMD) |
| `5595c6ae16` (#2749) | recovers from running out of memory at present |
| `ae0155addb` (#2728) | stops the boot cleanly when a system memory allocation fails |
| `b4b0e1c2d4` (#2747) | shares one slice of free memory between the admitted images |
| `d291493dfe` (#2741) | backs a large image densely on unified memory |
| `4278ad0ba3` (#2779) | runs HMMA on 8x8x8 cooperative matrices |
| `5865e88f02` (#2012) | native mesh draws ignore the vertex input their keys carry |
| `27c37087b4` (#1809) | bounds occlusion query reads after a silent GPU ring reset |
| `115b35f089`, `4333ae94e4`, `a4b19de621` | the acquire-drain correctness series of 18 November |
| `6edc1cc679`, `31b3ac2112` | Switch 2 Edition boot inputs |
| the Phase 12-14 symbols `UniformStreamReuse`, `StampWrite`, `UnlentDraw`, `TuringMacroJit`, `Fritchii` | the render follower and its fast paths |

The last row is a symbol check, not a line check: those names exist in the core, so the work they
name has a home there.

## Missing and worth a port

Ordered by value against the work of this fork: Ocarina of Time's frame rate and stalls, the memory
pool, and the swap store.

| Lichii commit | What it does | Size | Risk |
|---|---|---|---|
| `12d3d766b5` (#3197) | an acquire on a settled word that does not match waits on the 1 ms valve instead of draining the split; the back ends its idle spin at once; OoT's camera capture resets at the back's frame boundary | +62 −37, 8 files | low for the acquire part; the camera part needs code this fork does not have |
| `f27b5c44e1` (Phase 12) | GPURender `DeferFlush`, a render image cache, and a redundant constant-buffer bind skip | +528 −164, 16 files | high: it changes the render follower's state machine |
| `91f2160c85` (Phase 13) | `StampWrite` local dedup, a buffer `lru_tick`, a 16-slot render image cache, bulk `PackInto`/`ConfigureBack` writes | +220 −115, 10 files | medium |
| `11b248d0a4` (Phase 14) | fixes `UniformStreamReuse`'s WC BAR readback, an 8 MiB follower ring, 16-entry `clean_inval_pages`, a `FrontWrite` fast path | +63 −46, 5 files | medium |
| `6b68edb32b` | removes `MemoryManager` false sharing, adds a 4 KiB small-page TLB and inline SSE2 UBO/CB copies | +223 −41, 7 files | medium |
| `dc90a394a5` | 128-entry big-page TLB, a cached fast-draw parameter mask, `alignas(64)` on `g_delta`, an inline UBO mismatch check | +82 −18, 4 files | medium |
| `095fa7148b` | inlines the `GpuSplit` back-loop fast kinds, a 128-entry O(1) `clean_inval_table`, and stops `UnlentDraw` from spilling to the heap | +98 −62, 6 files | medium |
| `3f0d25bf02` (#2876) | keeps the query prefix scan inside the scanned slots, with a scan shader of its own | +331, mixed | low; half of it is already here |
| `4aa0ca5d9a` (#2886) | streams changing uniforms without the extra CPU copy | +22 −4 | low |

### The one to take first

`12d3d766b5` is the best ratio of value to risk. This fork's core counts a settled word that does
not match as a drain: `CheckWithoutDrain` returns `AcquireCheck::Drain` after
`Count(stats.drain_operation)`. Lichii's change returns `AcquireCheck::NotMet` and lets the 1 ms
valve carry the wait. The comment in this fork's own `puller.cpp` says Ocarina of Time drained
7,000 equal or mask acquires a second, 87% of its drains; the switch `EDEN_NX2_ACQUIRE_ANY` already
removes those. The change of `12d3d766b5` covers the remaining 13%, which are exactly the acquires
that stall the front while the back catches up.

The same commit also replaces `RequestIdleHook` with `RequestBackQuiet`, so that the back runs its
idle hook and marks `back_quiet` at once. This fork's `GpuSplit` has `back_quiet` and
`RequestIdleHook`, but not Lichii's `render_flush_active` / `render_wake` pair, which
`RequestBackQuiet` also signals. That half needs a port of the GPURender flush hook first, and it
belongs with Phase 12.

The OoT camera capture (`oot_back_camera_area`, `oot_back_actor_captured`) does not exist in this
fork's core, so its part of the commit does not apply.

## Not applicable here

- DLSS, FSR and the upscaler history (`#2715`, `#2764`, `#2813`, `#2830`, `#2611`): the console has
  neither DLSS nor the temporal upscaler these changes drive.
- The FPS Unlock cheat work (`#2179`, `#2313`, `#2314`, `#2317`, `#2318`): it edits a game's cheat
  codes, and this fork ships no cheat.
- macOS, MoltenVK, Android, Windows and the QML launcher: other targets.
- `sm: refuse bsd:s/bsd:a` (#Mario Kart World online hang): the console's online services are out of
  scope here.
- NVIDIA-specific global-memory search and HMMA paths on Pascal.

## Recommendation

1. Port `12d3d766b5`'s acquire change alone, with its unit test, behind the existing
   `EDEN_NX2_ACQUIRE_ANY` rule. It is small, and the test of the commit states the behaviour.
2. Measure it in an Ocarina of Time session, with `EDEN_SWAP_TIMERS=1` on: the count of drains and
   the stall times are in the log already.
3. Take Phase 12 to 14 as one piece only if the render follower is wanted on the console. They
   depend on each other, and Phase 12 rewrites the follower's state machine.
4. Re-run this check monthly: Lichii moves several hundred commits a month, and the same
   line-matching method says what is new.
