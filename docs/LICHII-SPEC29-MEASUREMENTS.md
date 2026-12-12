# SPEC 29: the series measured, phase by phase

This report states the SPEC 29 series in one place, for #41 and Refs #29. It names every phase,
the switch the phase carries and the state of that switch. It states the frame-rate window of the
phase against the phase before. Every number cites the console log that holds it. Console sessions
belong to the owner, so this report claims none of them. A table cell with no committed log says
`pending: owner console session`.

The report covers the port phases of #29 in landing order:
[Phase 9 to 11](LICHII-SPEC29-PHASE9-11.md), Phase 12 to 14, the seven #3166 and perf-trio ports,
the four OoT passes, the fixes, and the render thread default of #36.

## Method

The protocol is [docs/OOT-BASELINE.md](OOT-BASELINE.md). The route is Kokiri Forest, then the first
room of the Deku Tree. A session sets `EDEN_CPU_FRAME=1`. The report reads the `EDEN_CPU_FRAME`
windows and computes fps (weighted) as the sum of `frames` divided by the sum of `seconds`, over the
steady windows. The baseline pair differs in one line of `env.txt`: `EDEN_NX2_RENDER_FOLLOWER=1`
against `EDEN_NX2_RENDER_FOLLOWER=0`.

The baseline build is `222054da90` ([#43 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878)).
That session ran with `EDEN_NX2_RENDER_FOLLOWER=0` and every port switch unset, which is off. Its
steady windows give 60.0 fps before the tree (6 windows), 33.7 fps in the Deku Tree (13 windows) and
19.2 fps in Kokiri Forest (17 windows).

The baseline build already carries the Phase 9 to 14 port, with each phase switch off. `f634d8dc96`
(the #3197 acquire half of #35) is an ancestor of `222054da90`.

## The port phases

The "window" cell states the frame rate against the phase before. The "log" cell names the session
that holds it. No phase has a committed window of its own, so every window cell is pending.

| # | Phase | Ticket | `EDEN_*` switch (default) | State in this tree | Window against the phase before | Log |
|---:|---|---|---|---|---|---|
| 1 | Phase 9: unlent ring emplacement, constant-buffer page cache, clean-invalidation cache | #44 | `EDEN_NX2_PORT_PHASE9` (off) | landed as `b0c36fa7bf`; switch off | pending: owner console session | pending: owner console session |
| 2 | Phase 10: GPUBack hot path, owed-word filter, read-download fence skip | #44 | `EDEN_NX2_PORT_PHASE10` (off) | landed as `c76275b880`; switch off | pending: owner console session | pending: owner console session |
| 3 | Phase 11: unlent `FlushRegionForRead`, early downloads, dynamic pipeline key mask | #44 | `EDEN_NX2_PORT_PHASE11` (off) | landed as `1c25d22c68`; switch off | pending: owner console session | pending: owner console session |
| 4 | Phase 12: deferred render flush, render image cache, binding skips | #45 | `EDEN_NX2_PORT_PHASE12` (off) | landed as `061dfa2729`; switch off | pending: owner console session | pending: owner console session |
| 5 | Phase 13: write-combined uniform stream, local write dedup, buffer LRU tick | #45 | `EDEN_NX2_PORT_PHASE13` (off) | landed as `6223b11352`; switch off | pending: owner console session | pending: owner console session |
| 6 | Phase 14: deeper follower ring, 16-page clean-invalidation generation cache | #45 | `EDEN_NX2_PORT_PHASE14` (off) | landed as `f4d37d6957`; switch off | pending: owner console session | pending: owner console session |
| 7 | Frame pacing: MKW frame ahead, split frame tick, 150 us front sleep | #54 | `EDEN_NX2_PORT_FRAMEPACING` (off) | landed as `5fc7654c15` with the fix `5dd31b8670`; switch off | pending: owner console session | pending: owner console session |
| 8 | #3166 common and core fast paths, with the Swap file setting | #55 | `EDEN_NX2_PORT_PERF_COMMON` (off) | landed as `a5e4cabc23`, with `362ad2e223`; switch off | pending: owner console session | pending: owner console session |
| 9 | #3166 zero-drain split sync and pusher fast paths | #56 | `EDEN_NX2_PORT_PERF_GPU` (off) | declared in `nx2_port_switches.h`; no consuming code in this tree; #56 open | pending: owner console session | pending: owner console session |
| 10 | #3166 buffer, texture, query and sampler fast paths | #57 | `EDEN_NX2_PORT_PERF_CACHES` (off) | declared in `nx2_port_switches.h`; no consuming code in this tree; #57 open | pending: owner console session | pending: owner console session |
| 11 | Back-loop inline kinds and the 128-entry clean-page table | #58 | `EDEN_NX2_PORT_BACK_FAST` (off) | declared in `nx2_port_switches.h`; no consuming code in this tree; #58 open | pending: owner console session | pending: owner console session |
| 12 | 128-entry big-page TLB, cached fast-draw mask, aligned delta | #59 | `EDEN_NX2_PORT_PAGE_TLB` (off) | declared in `nx2_port_switches.h`; no consuming code in this tree; #59 open | pending: owner console session | pending: owner console session |
| 13 | MemoryManager false sharing, 4 KiB small-page TLB, inline copies | #60 | `EDEN_NX2_PORT_MEM_FAST` (off) | declared in `nx2_port_switches.h`; no consuming code in this tree; #60 open | pending: owner console session | pending: owner console session |
| 14 | GPUBack split sync, buffer cache and pipeline fast paths | #37 | the switches the Lichii commits carry | not in this tree; #37 open | pending: owner console session | pending: owner console session |
| 15 | Hyrule Field at 60 FPS, with the fog and read-race repair | #38 | the switches `cc549b0d15` and `bfa3287233` carry | not in this tree; #38 open | pending: owner console session | pending: owner console session |
| 16 | Vertex dirty flags across an unlent clear | #39 | the switch `1fcb83b331` carries | not in this tree; #39 open | pending: owner console session | pending: owner console session |
| 17 | Unlent, deferred-uniform and repack fixes (five commits) | #40 | the switches `a4346bf5fa`, `6fd277e6b3`, `3c46311fd0`, `c8aa9e0a82` and `faafd6d700` carry | not in this tree; #40 open. The #78 subset (`c8aa9e0a82`, `3c46311fd0`, `6fd277e6b3`) is in the tree behind its own switches | pending: owner console session | pending: owner console session |
| 18 | Render thread default and its dedicated core | #36 | `EDEN_NX2_PORT_RENDER_THREAD` (kill switch: unset or `1` lets the `render_thread` setting decide, and it defaults on); `EDEN_NX2_PORT_RENDER_CORE` (off) | landed as `b07c5e1c62`; the render thread ships on | pending: owner console session | pending: owner console session |

The port docs state that no phase renames, removes or reorders a log field, and that no phase
changes the on-disk format of the swap store ([Phase 9 to 11](LICHII-SPEC29-PHASE9-11.md)).

## The fix tickets with their own switches

The fixes fold into the phase they repair. Each fix that carries its own switch is listed here, so a
regression names its switch.

| Fix | Ticket | `EDEN_*` switch (default) | State in this tree | Window | Log |
|---|---|---|---|---|---|
| Submit on the split's owner thread | #48 | `EDEN_NX2_SUBMIT_OWNER` (unset = on; `0` = off) | landed as `e54e48c273`; switch on | 34.1 fps in the Deku Tree (33.5-35.9) and 19.5 fps in Kokiri Forest (18.6-20.3), against the baseline 33.7 and 19.2 | [#48 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/48#issuecomment-7611925584) |
| Drain valve stamp after the drain and its fences | #49, #75 | `EDEN_NX2_DRAIN_STAMP_AFTER` (on) | landed as `4450367977` and `5050780275`; switch on | pending: owner console session | pending: owner console session |
| 32-bit global ATOM and RED INC and DEC | #50 | no new switch | landed as `99c5973ef0` | pending: owner console session | pending: owner console session |
| Typeless storage view keyed by texture type | #51 | `EDEN_NX2_TYPELESS_VIEW_BY_TYPE` (off) | landed as `598d76e596`; switch off | pending: owner console session | pending: owner console session |
| Masked, in-pass and sparse clear fixes | #52 | `EDEN_NX2_CLEAR_FIXES` (on) | landed as `a5887dbdd8`; switch on | pending: owner console session | pending: owner console session |
| Mesh NaN-corner drop | #53 | `EDEN_NX2_MESH_NAN_DROP` (off) | landed as `40bdb1ee20`; switch off | pending: owner console session | pending: owner console session |
| Pure refactors without a switch | #66 | no switch | landed as `7171af7ef9` and `9cb9dab2c4` | pending: owner console session | pending: owner console session |
| Trap, deadlock and payload-race fixes | #78 | `EDEN_NX2_READ_TRAP_RETENTION`, `EDEN_NX2_RENDER_LOCK_PARK_VERIFY`, `EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES`, `EDEN_NX2_RENDER_PAYLOAD_GUARD`, `EDEN_NX2_RENDER_LOCK_ORDER` (all off) | landed as `888faeee2f`; switches off | pending: owner console session | pending: owner console session |
| Hinted cube array Maxwell GOB order | #79 | `EDEN_NX2_PORT_CUBE_GOB` (off) | landed as `8d1b116fa0` and `489ff8746f`; switch off | pending: owner console session | pending: owner console session |
| Per-phase render profiler | #85 | `EDEN_PROFILE` (off) | landed as `3184b56545`; switch off | not a frame-rate switch; it writes one timing line per second | pending: owner console session |
| A trace switch must not change the wait slice | #90 | no new switch; `EDEN_NX2_FOLLOWER_TRACE` stays off | landed as `7d73a3f600` | pending: owner console session | pending: owner console session |

## The measured runs on file

These are the only runs on file. Every number below is copied from the cited comment.

| Run | Build | Switches | Deku Tree fps | Kokiri Forest fps | Log |
|---|---|---|---|---|---|
| Baseline, session B | `222054da90` | `EDEN_NX2_RENDER_FOLLOWER=0`; every port switch unset (off) | 33.7 (weighted) | 19.2 (weighted) | [#43 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878) |
| #48 only | the #48 landing (artifact `16492252424`, gate run `48717781417`); the comment names no commit sha | `EDEN_NX2_SUBMIT_OWNER` unset (on); the other new switches unset | 34.1 (33.5-35.9) | 19.5 (18.6-20.3) | [#48 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/48#issuecomment-7611925584) |
| Every new switch on | `40bdb1ee20` | `EDEN_NX2_SUBMIT_OWNER=1`, `EDEN_NX2_DRAIN_STAMP_AFTER=1`, `EDEN_NX2_TYPELESS_VIEW_BY_TYPE=1`, `EDEN_NX2_CLEAR_FIXES=1`, `EDEN_NX2_PORT_PERF_COMMON=1`, `EDEN_NX2_MESH_NAN_DROP=1`, `EDEN_NX2_RENDER_FOLLOWER=0` | 34.6 | 19.8 (18.8-20.4, 11 windows) | [#29 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/29#issuecomment-7619162397) |
| Live default session | `980c9cedaa` | default switches; `EDEN_NX2_FOLLOWER_TRACE` off | median 33.6 over 40 windows (min 33.3, max 34.0) | not recorded | [#43 comment of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7651603234) |

The largest measured difference is +0.9 fps in the Deku Tree (33.7 to 34.6) and +0.6 fps in Kokiri
Forest (19.2 to 19.8) between the baseline and the all-switches-on run. The comment that holds the
all-switches-on numbers says the difference stays inside the spread between windows. The live
session of 2026-12-12 is a single scene and only the default switches; it is not a phase window.

## Baseline check

The check has two parts.

1. **A run with the ports' switches off matches the baseline.** The baseline run is such a run: build
   `222054da90`, every port switch unset, and `EDEN_NX2_RENDER_FOLLOWER=0`. Its windows are 33.7 fps
   in the Deku Tree and 19.2 fps in Kokiri Forest ([#43 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/43#issuecomment-7611682878)).
   No later build has a committed run with every port switch off against that reference. The check
   against a later build is `pending: owner console session`.
2. **A switchless patch is confirmed by reverting its phase branch.** The switchless units in this
   tree are `7171af7ef9` and `9cb9dab2c4` (both #66). They landed without an `EDEN_*` switch, so a
   revert is the only way to A/B them on the console. No committed log shows such a revert. The
   check is `pending: owner console session`.

## Largest gain and largest risk

**Largest gain: Phase 12 to 14.** No phase has a committed window, so no phase has a measured gain.
The series itself points at Phase 12 to 14. Issue #29 states that this phase rewrites the render
follower's state machine, and that it is the one phase that does so. The owner's session on
2026-12-12 records 18 to 60 fps windows with the follower off and names the follower as the
read-ahead that holds the frame rate
([#61 comment of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7642984131)).
The phase's own window stays `pending: owner console session`, so the title rests on that evidence,
not on a phase window.

**Largest risk: the render thread default of #36.** It makes the render thread on for every session
by default (`EDEN_NX2_PORT_RENDER_THREAD` is a kill switch, and `render_thread` defaults on). The
same follower path stops rendering after the loading screen in 3 of 3 tries with the switch on
([#61 comment of 2026-12-11](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7611682952);
[third reproduction](https://github.com/sbihaiko/EglantinePS5/issues/61#issuecomment-7611999698)).
Issue #61 is still open. The crash and frame-rate checks that would catch this regression on the
shipped default are listed as owner-pending in the #36 status comment
([#36 comment of 2026-12-12](https://github.com/sbihaiko/EglantinePS5/issues/36#issuecomment-7652107805)).
A default-on path that is known to hang on the measured route is the largest risk in the series.

## Pending console measurements

Each item below is a cell that says `pending: owner console session`. The owner runs the protocol of
[docs/OOT-BASELINE.md](OOT-BASELINE.md) for each one.

1. The window of Phase 9, Phase 10 and Phase 11, each against the phase before.
2. The window of Phase 12, Phase 13 and Phase 14, each against the phase before.
3. The window of the frame pacing port (#54) and the #3166 common/core port (#55).
4. The window of the #3166 split-sync, cache, back-loop, page-TLB and memory ports (#56 to #60),
   after each one lands.
5. The window of the GPUBack split sync (#37), the Hyrule Field pass (#38), the vertex dirty-flag
   fix (#39) and the five #40 fixes, after each one lands.
6. The window of the render thread default and its core (#36).
7. The window of each fix in the fix table: #49/#75, #50, #51, #52, #53, #78, #79 and #90.
8. The switch-off run on a later build, against the baseline of `222054da90`.
9. The revert run of the switchless units `7171af7ef9` and `9cb9dab2c4` (#66).
10. The device-memory peak of each phase. No committed session holds one; the protocol names the
    line, and the report leaves the number out rather than invent it.

## Sources

- Phase switch names, defaults and descriptions: `Eglantine/src/video_core/nx2_port_switches.h`.
- Phase 9 to 11 landing and switches: [docs/LICHII-SPEC29-PHASE9-11.md](LICHII-SPEC29-PHASE9-11.md).
- Measurement protocol and record template: [docs/OOT-BASELINE.md](OOT-BASELINE.md).
- `EDEN_NX2_SUBMIT_OWNER` and `EDEN_NX2_DRAIN_STAMP_AFTER` defaults: `README.md` and
  [docs/OOT-MEMORY.md](OOT-MEMORY.md).
- The console logs: the issue comments cited in each row. No console log file is committed to this
  repository.
