# SPEC 29: the series measured, phase by phase

This report states the SPEC 29 series in one place, for #41 and Refs #29. It lists every phase with
the `EDEN_*` switch or switches it carries and the default of each switch. It gives the frame-rate
window of the phase and the gain of the phase against the phase before. Every number cites the
console log that holds it.

Console sessions belong to the owner. No console session ran for this report, and this report
claims none. Where no cited log holds a window, the cell says `pending owner console measurement`.

## Method

The numbers come from `EDEN_CPU_FRAME` windows of about 5.4 s. The frame rate of a scene is the
weighted mean over its steady windows: the sum of `frames` divided by the sum of `seconds`. The
route is the owner's route in #43: the first room of the Deku Tree and Kokiri Forest. The baseline
is build `222054da90`, with `EDEN_NX2_RENDER_FOLLOWER=0` and every port switch unset
([#43 baseline record](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878)).

The switches and their defaults are in `Eglantine/src/video_core/nx2_port_switches.h`, which
`VideoCore::CreateGPU` reads once at start. `EDEN_NX2_PORT_RENDER_THREAD` is the one kill switch: it
counts when it is `0`, and unset or `1` lets the `render_thread` setting decide. No phase renames,
removes or reorders an existing log field, and no phase changes the on-disk format of the swap
store ([Phase 9 to 11](LICHII-SPEC29-PHASE9-11.md)).

## Provenance of the phases

The series lands in Lichii's order. "Not in this tree" means the ticket is open and the tree holds
no consuming code for those switches.

| Phase | Ticket | Lichii commit | Port commit in this tree |
|---|---|---|---|
| Phase 9: unlent ring emplacement, constant-buffer page cache, clean-invalidation cache | #44 | `26c26cb49b` | `b0c36fa7bf` |
| Phase 10: GPUBack hot paths, zero-init emplacement, owed-word filter, read-download fence skip | #44 | `86d2f62624` | `c76275b880` |
| Phase 11: unlent `FlushRegionForRead` and early downloads, dynamic-aware pipeline key mask | #44 | `c96f32983a` | `1c25d22c68` |
| Phase 12: deferred render flush, render image cache, constant-buffer and uniform binding skips | #45 | `f27b5c44e1` | `061dfa2729` |
| Phase 13: write-combined uniform stream, local write dedup, buffer LRU tick | #45 | `91f2160c85` | `6223b11352` |
| Phase 14: deeper follower ring, 16-page clean-invalidation generation cache | #45 | `11b248d0a4` | `f4d37d6957` |
| Frame pacing: MKW frame ahead, split frame tick, 150 us front sleep | #54 | `b3a4dd6cf4` | `f72f96acc3`, landed as `5dd31b8670` |
| #3166 common and core fast paths | #55 | `8ff6f22848` | `39915e2a10`, landed as `a5e4cabc23` |
| #3166 zero-drain split sync and pusher fast paths | #56 | `ece7ec6e7a` | `f572458330`; not in this tree |
| #3166 buffer, texture and Vulkan fast paths | #57 | `2867d5cb6e` | `88863764c5`; not in this tree |
| Back-loop inline kinds and the 128-entry clean-page table | #58 | `095fa7148b` | `2f3fa2a868`, every part behind `EDEN_NX2_PORT_BACKLOOP`; unset runs the base path |
| 128-entry big-page TLB, cached fast-draw mask, aligned delta | #59 | `dc90a394a5` | `a47ee5a9ce`, every part behind `EDEN_NX2_PORT_PAGE_TLB`; unset runs the base path; the uniform-stream rewrite stays out |
| MemoryManager false sharing, 4 KiB small-page TLB, inline copies | #60 | `6b68edb32b` | the port commit in this branch, every part behind `EDEN_NX2_PORT_MEM_FAST`; unset runs the base path; the single-page constant-buffer compare and the CbData inline copy stay out |
| GPUBack split sync, buffer cache and pipeline fast paths | #37 | `53e049bf50`, `05c43ff125`, `cf46367f37`, `0f13dd08c9`, `6e429eb4c3`, `12d3d766b5` | not in this tree |
| Hyrule Field at 60 FPS, with the fog and read-race repair | #38 | `cc549b0d15`, `bfa3287233` | not in this tree |
| Vertex dirty flags across an unlent clear | #39 | `1fcb83b331` | not in this tree |
| Unlent, deferred-uniform and repack fixes | #40 | `a4346bf5fa`, `6fd277e6b3`, `3c46311fd0`, `c8aa9e0a82`, `faafd6d700` | the #78 subset (`6fd277e6b3`, `3c46311fd0`, `c8aa9e0a82`) is in the tree behind its own switches |
| Render thread default and its dedicated core | #36 | `b04bdf269e` | `b07c5e1c62` |

The Phase 9 to 14 provenance follows [docs/LICHII-SPEC29-PHASE9-11.md](LICHII-SPEC29-PHASE9-11.md)
and the port commits' own messages.

## Every phase, its switches and its window

The "window" column gives the frame rate of the phase. The "gain" column gives the difference
against the phase before it. A gain is a measurement only when a cited log holds both arms.

| # | Phase | `EDEN_*` switch (default) | Window | Gain against the phase before | Log |
|---:|---|---|---|---|---|
| 1 | Phase 9 | `EDEN_NX2_PORT_PHASE9` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 2 | Phase 10 | `EDEN_NX2_PORT_PHASE10` (off) | Deku Tree: 32.6 with the switch on; 34.6–37.5 with it off | −2.0 to −4.9 fps against every phase off (no gain); against Phase 9: pending owner console measurement | [#41 A/B of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/41#issuecomment-7609569518) |
| 3 | Phase 11 | `EDEN_NX2_PORT_PHASE11` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 4 | Phase 12 | `EDEN_NX2_PORT_PHASE12` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 5 | Phase 13 | `EDEN_NX2_PORT_PHASE13` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 6 | Phase 14 | `EDEN_NX2_PORT_PHASE14` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 7 | Frame pacing (#54) | `EDEN_NX2_PORT_FRAMEPACING` (off) | pending owner console measurement | pending owner console measurement | no committed log; the owner run is #65 |
| 8 | #3166 common/core (#55) | `EDEN_NX2_PORT_PERF_COMMON` (off) | pending owner console measurement | pending owner console measurement | no phase log; the combined run is in the runs table |
| 9 | #3166 split sync (#56) | `EDEN_NX2_PORT_PERF_GPU` (off; declared, no consuming code) | pending owner console measurement | pending owner console measurement | no committed log |
| 10 | #3166 buffer/texture (#57) | `EDEN_NX2_PORT_PERF_CACHES` (off; declared, no consuming code) | pending owner console measurement | pending owner console measurement | no committed log |
| 11 | Back-loop (#58) | `EDEN_NX2_PORT_BACKLOOP` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 12 | Page TLB (#59) | `EDEN_NX2_PORT_PAGE_TLB` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 13 | MemoryManager (#60) | `EDEN_NX2_PORT_MEM_FAST` (off) | pending owner console measurement | pending owner console measurement | no committed log |
| 14 | GPUBack split sync (#37) | the switches the Lichii commits carry (not in this tree; off by default when ported) | pending owner console measurement | pending owner console measurement | no committed log |
| 15 | Hyrule Field (#38) | the switches `cc549b0d15` and `bfa3287233` carry (not in this tree; off by default when ported) | pending owner console measurement | pending owner console measurement | no committed log |
| 16 | Vertex dirty flags (#39) | the switch `1fcb83b331` carries (not in this tree; off by default when ported) | pending owner console measurement | pending owner console measurement | no committed log |
| 17 | Five fixes (#40) | `EDEN_NX2_READ_TRAP_RETENTION`, `EDEN_NX2_RENDER_LOCK_PARK_VERIFY`, `EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES`, `EDEN_NX2_RENDER_PAYLOAD_GUARD`, `EDEN_NX2_RENDER_LOCK_ORDER` (all off) for the landed #78 subset; the other fixes keep the switch their Lichii commit carries | pending owner console measurement | pending owner console measurement | no committed log |
| 18 | Render thread default (#36) | `EDEN_NX2_PORT_RENDER_THREAD` (kill switch: `0` = off; unset or `1` = the `render_thread` setting decides, and it defaults on); `EDEN_NX2_PORT_RENDER_CORE` (off) | pending owner console measurement | pending owner console measurement | no phase log; the default session is in the runs table |

## The runs on file

This is every console run that a ticket holds. Each number is copied from the cited comment.

| Run | Build | Switches | Scene | fps | Log |
|---|---|---|---|---|---|
| Baseline, run B | `222054da90` | `EDEN_NX2_RENDER_FOLLOWER=0`; every port switch unset (off) | Before the tree | 60.0 (weighted, 6 windows) | [#43 baseline record](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878) |
| Baseline, run B | `222054da90` | same | Deku Tree | 33.7 (weighted, 13 windows) | [#43 baseline record](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878) |
| Baseline, run B | `222054da90` | same | Kokiri Forest | 19.2 (weighted, 17 windows) | [#43 baseline record](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878) |
| Phase 10 off | `222054da90` | `EDEN_NX2_PORT_PHASE10` unset | Deku Tree, same room and camera | 34.6–37.5 (mean) | [#41 A/B of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/41#issuecomment-7609569518) |
| Phase 10 on | `222054da90` | `EDEN_NX2_PORT_PHASE10=1` | Deku Tree, same room and camera | 32.6 (mean) | [#41 A/B of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/41#issuecomment-7609569518) |
| #48 only | artifact `16492252424` | `EDEN_NX2_SUBMIT_OWNER` unset (on); other new switches unset | Deku Tree | 34.1 (33.5–35.9) | [#48 measurement of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/48#issuecomment-7611925584) |
| #48 only | artifact `16492252424` | same | Kokiri Forest | 19.5 (18.6–20.3) | [#48 measurement of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/48#issuecomment-7611925584) |
| Every new switch on | `40bdb1ee20` | `EDEN_NX2_SUBMIT_OWNER=1`, `EDEN_NX2_DRAIN_STAMP_AFTER=1`, `EDEN_NX2_TYPELESS_VIEW_BY_TYPE=1`, `EDEN_NX2_CLEAR_FIXES=1`, `EDEN_NX2_PORT_PERF_COMMON=1`, `EDEN_NX2_MESH_NAN_DROP=1`, `EDEN_NX2_RENDER_FOLLOWER=0` | Deku Tree | 34.6 | [#29 session of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/29#issuecomment-7619162397) |
| Every new switch on | `40bdb1ee20` | same | Kokiri Forest | 19.8 (18.8–20.4, 11 windows) | [#29 session of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/29#issuecomment-7619162397) |
| Live default session | `980c9cedaa` | default switches; `EDEN_NX2_FOLLOWER_TRACE` off | one scene | median 33.6 (min 33.3, max 34.0), 40 windows | [#43 live session of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7651603234) |

The largest measured difference between the baseline and any run with the new switches on is +0.9
fps in the Deku Tree (33.7 to 34.6) and +0.6 fps in Kokiri Forest (19.2 to 19.8). The comment that
holds the all-switches-on numbers says the difference stays inside the spread between windows. The
live session of 2026-12-12 covers one scene and only the default switches, so it is not a phase
window.

## Baseline check

The check has two parts.

1. **A run with every port switch off must match the baseline.** On file, the baseline
   `222054da90` is such a run: every port switch unset and `EDEN_NX2_RENDER_FOLLOWER=0`. It gives
   33.7 fps in the Deku Tree and 19.2 fps in Kokiri Forest
   ([#43 baseline record](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878)).
   A later build with every port switch off against that reference is
   `pending owner console measurement`.
2. **A switchless patch is confirmed by reverting its phase branch.** The switchless units in this
   tree are `7171af7ef9` (a pure refactor of #66) and `9cb9dab2c4` (the #66 `try_lock` behaviour
   change, with no switch). A revert of the phase branch is the only A/B for `9cb9dab2c4`. No
   committed log shows that revert, so the check is `pending owner console measurement`.

## Largest gain and largest risk

**Largest gain: Phase 12 to 14, not yet measured.** No phase has a measured positive window on
file. The only phase with a console A/B is Phase 10, and its gain is negative: 32.6 fps against
34.6–37.5 ([#41 A/B of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/41#issuecomment-7609569518)).
Phase 12 to 14 is the largest expected gain, and this is a hypothesis, not a measurement. Phase 12
is the one phase that rewrites the render follower's state machine
([docs/LICHII-B29-PIN-2026-12-10.md](LICHII-B29-PIN-2026-12-10.md)). The owner's session of
2026-12-12 measured windows from 18 to 60 fps with the follower off, and that comment names the
follower as the read-ahead that holds the frame rate
([#61 comment of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7642984131)).
The phase's own window stays `pending owner console measurement`.

**Largest risk: the render thread default of #36.** It makes the render thread on for every session
by default (`EDEN_NX2_PORT_RENDER_THREAD` is a kill switch, and `render_thread` defaults on)
([#36 status of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/36#issuecomment-7652107805)).
The same follower path stopped rendering after the loading screen in 3 of 3 tries with the switch
on ([#61 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7611682952);
[third reproduction](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7611999698)).
Issue #61 is still open. A default-on path that is known to hang on the measured route is the
largest risk in the series.

The source survey puts the second-largest risk on Phase 12, rated high because it rewrites the
follower's state machine ([docs/LICHII-B29-PIN-2026-12-10.md](LICHII-B29-PIN-2026-12-10.md)).

## Pending console measurements

Each item below is a cell that says `pending owner console measurement`. The owner runs the #43
route for each one.

1. The window of Phase 9 and the window of Phase 10 against Phase 9.
2. The windows of Phase 11, Phase 12, Phase 13 and Phase 14, each against the phase before.
3. The windows of frame pacing (#54) and the #3166 common/core port (#55).
4. The windows of the #3166 split-sync, buffer/texture, back-loop, page-TLB and memory ports
   (#56 to #60), after each one lands.
5. The windows of the GPUBack split sync (#37), the Hyrule Field pass (#38), the vertex dirty-flag
   fix (#39) and the five #40 fixes, after each one lands.
6. The window of the render thread default and its core (#36).
7. The switch-off run on a later build, against the baseline of `222054da90`.
8. The revert run of the switchless #66 change `9cb9dab2c4`.
9. The device-memory peak of every phase. No committed session holds one, so this report leaves
   the number out rather than invent it.

## Sources

- Switch names and defaults: `Eglantine/src/video_core/nx2_port_switches.h`.
- Phase 9 to 11 landing, switches and the log-field rule:
  [docs/LICHII-SPEC29-PHASE9-11.md](LICHII-SPEC29-PHASE9-11.md).
- Phase risk ratings and the follower state-machine rewrite:
  [docs/LICHII-B29-PIN-2026-12-10.md](LICHII-B29-PIN-2026-12-10.md) and
  [docs/LICHII-DECEMBER.md](LICHII-DECEMBER.md).
- The console numbers: the issue comments cited in each row. No console log file is committed to
  this repository.
