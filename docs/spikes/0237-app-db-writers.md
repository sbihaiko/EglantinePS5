# app.db writers and registration reset (spike 5 of spec #195, issue #237)

This spike finds three facts on the console. It finds which component writes `app.db` in each case.
It finds whether a registration resets the `visible` value of a tile. It finds how SQLite locking
behaves while the live writers run. The spike uses one test row. It restores that row at the end.

**Current status.** The baseline case ran on the console on 2026-12-21 (firmware 11.20). The trigger cases
ran on the console in a second pass. The section "Trigger cases of 2026-12-21" below holds the results.

## What the repository holds

- Write, journal and restore: commit `7e49e02094`, issue #208 (closed).
- Measurement mode: `EDEN_TILE_FILTER=measure`, source in `headless/tile_filter/single_write.cpp`.
- Tally logic and host check: `headless/visibility_measure.h`, `headless/visibility_measure_check.cpp`.

## Switches for the measurement

| Switch | Value for this run |
|---|---|
| `EDEN_TILE_FILTER` | `measure` |
| `EDEN_VISIBILITY_MEASURE` | `1` |
| `EDEN_VISIBILITY_WRITE` | `1` |
| `EDEN_VISIBILITY_MEASURE_CASE` | the case label of the run, from the table in Results |
| `EDEN_VISIBILITY_WRITE_USER` | the table suffix of the one test user |
| `EDEN_VISIBILITY_WRITE_TITLE` | the forwarder title ID of the one test tile |

The mode refuses to run when a switch is off. It refuses a case label that holds a character
other than a letter, a digit, a hyphen or an underscore, or that is longer than 32 characters.

## What the mode does

1. It reads the row. The row must hold `visible = 1`. Otherwise the mode stops and writes nothing.
2. It runs the single-tile write from spike 4. The write takes a snapshot and a journal, sets
   `visible = 0` and verifies the row.
3. It samples for 60 seconds. Every 250 ms it reads the row, and it stamps the sizes and times of
   `app.db`, `app.db-journal` and `app.db-wal`. Every 1 second it runs a `BEGIN IMMEDIATE` probe
   and rolls back. The probe changes no data.
4. It restores the row through the journal from step 2.
5. It reads the row again and writes the summary.

The reads and the probe use no busy wait. A lock held by another writer shows as a result code.
The mode writes `visibility-measure.log` in the output directory.

## Limits to keep in mind

- The mode sees when a file changes. It does not see which process changed it. The writer of a case
  is the component that the owner triggers, when a stamp change follows the trigger time. The owner
  records the trigger time for each case.
- The window is 60 seconds. A trigger that starts after the window does not appear in the log.
- Stamps use whole seconds for modification times. A second change in the same second shows as a
  size change only.

## Procedure for the owner

Run one case at a time. Start with `baseline`. Repeat the procedure for each trigger case in the
table below.

1. Confirm that the test row holds `visible = 1`. Use the existing inspect or read path.
2. Set the switches in the table above in `/data/eglantineps5/env.txt`. Set `EDEN_VISIBILITY_MEASURE_DETACH=1`
   and `EDEN_VISIBILITY_MEASURE_DELAY_S=<seconds>`, from `0` to `600`. Use `EDEN_VISIBILITY_MEASURE_CASE=baseline`
   for the first run.
3. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`. Do not use `hbldr`.
   With detach on, `exec` returns at once and releases the Ariel gate. The run continues in the background.
4. Start the trigger for the case after the delay has passed, within the first 30 seconds of the window.
   The delay starts when `exec` returns. Record the wall-clock time of the trigger. The `baseline` case has no trigger.
5. Wait until `visibility-measure.log` holds the line `TILE_FILTER measure exit=`. The window is 60 seconds
   after the delay. `exit=0` means the row was restored. A refusal before detach shows as the `exec` result
   and a `refused_delay` line, with no `exit=` line.
6. Pull `visibility-measure.log` and `visibility-write.log` from `/data/eglantineps5/tile-filter` with FTP.
   Keep both files private. They hold the table suffix of a real user. Do not commit them or attach them to an issue.
7. Copy only the result values into the slots below. Do not copy the user suffix, the title ID or any path.
8. Set `EDEN_TILE_FILTER=0`. Remove `EDEN_VISIBILITY_MEASURE`, `EDEN_VISIBILITY_WRITE`,
   `EDEN_VISIBILITY_MEASURE_DETACH` and `EDEN_VISIBILITY_MEASURE_DELAY_S` from `env.txt`.
9. Repeat from step 1 for the next case.

## Results

Fill one row for each case. Use the summary line from `visibility-measure.log`.

### Writer per case

| Case label | Trigger | Stamp change at (ms) | Trigger time | Writer named | Result |
|---|---|---|---|---|---|
| `baseline` | none | only the mode's own write (`writer_changes=1`) | not applicable | none | pass |
| `shadowmountplus-registration` | ShadowMountPlus registration | not yet measured | not yet measured | not yet measured | not yet measured |
| `forwarder-sweep` | EglantinePS5 forwarder sweep | not yet measured | not yet measured | not yet measured | not yet measured |
| `recreated-tile` | recreated tile | not yet measured | not yet measured | not yet measured | not yet measured |
| `title-id-reuse` | title ID reuse | not yet measured | not yet measured | not yet measured | not yet measured |

### Registration reset of `visible`

| Case label | `changes` | `resets_to_visible` | Reset seen at (ms) | Result |
|---|---|---|---|---|
| `baseline` | 0 | 0 | not applicable | pass |
| `shadowmountplus-registration` | not yet measured | not yet measured | not yet measured | not yet measured |
| `forwarder-sweep` | not yet measured | not yet measured | not yet measured | not yet measured |
| `recreated-tile` | not yet measured | not yet measured | not yet measured | not yet measured |
| `title-id-reuse` | not yet measured | not yet measured | not yet measured | not yet measured |

### SQLite locking behaviour

| Case label | `read_busy` | `read_locked` | `read_other` | `lock_probes` | `lock_ok` | `lock_busy` | `lock_locked` | Result |
|---|---|---|---|---|---|---|---|---|
| `baseline` | 0 | 0 | 0 | 60 | 60 | 0 | 0 | pass |
| `shadowmountplus-registration` | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured |
| `forwarder-sweep` | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured |
| `recreated-tile` | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured |
| `title-id-reuse` | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured | not yet measured |

### Restored row value

| Case label | `restored visible` | `restored code` | Final `result` line | Result |
|---|---|---|---|---|
| `baseline` | 1 | 0 | `result=ok` | pass |
| `shadowmountplus-registration` | not yet measured | not yet measured | not yet measured | not yet measured |
| `forwarder-sweep` | not yet measured | not yet measured | not yet measured | not yet measured |
| `recreated-tile` | not yet measured | not yet measured | not yet measured | not yet measured |
| `title-id-reuse` | not yet measured | not yet measured | not yet measured | not yet measured |

The restored row passes when `restored visible=1`, `restored code=0` and `result=ok`.

## Console run of 2026-12-21

Three windows ran. Each window read the row 240 times and ran 60 lock probes. Each window ended with
`changes=0`, `resets_to_visible=0`, `read_busy=0`, `lock_busy=0`, `lock_locked=0`, `restored visible=1`,
`restored code=0` and `result=ok`. Only the baseline window counts as a measured case.

1. `baseline`: no trigger. The only `app.db` stamp change was the mode's own write.
2. Window labelled `shadowmountplus-registration`: the trigger was a rewrite of the test tile's
   `sce_sys/icon0.png` with the same bytes. ShadowMountPlus did not register the tile again. Its log shows
   no install line in the window. So this window is a second baseline, not a registration case.
3. Window labelled `smp-startup-sync`: the plan was a ShadowMountPlus restart inside the window.
   Ariel runs one gated command at a time. While the payload ran under `exec`, every `kill` and `exec`
   for ShadowMountPlus returned `approval_busy`. So the trigger did not run, and this window is a third baseline.

Facts found on the way:

- ShadowMountPlus reloads its `app.db` title list after every `app.db` write. It logs
  `[DB] loaded app.db title list` about 8 s after each write of the mode. It did not change the row.
- ShadowMountPlus logs `[REG] Installed NEW!` only for a title that `app.db` does not hold. A rewrite of a
  registered tile's art does not register it again.
- A ShadowMountPlus restart through Ariel left the old process as a zombie. The new process did not stay up.
  The console restarted about 5 minutes later. The cause of that restart is not known. The autoloader then
  started ShadowMountPlus again. The test row stayed
  `visible=1` for both test users after the restart. The row was not hidden during that restart, so this is
  not a reset measurement.

How to measure the trigger cases: start the trigger from a channel other than Ariel `exec`, or give the mode
a start delay so the trigger runs first. The registration case needs a tile that `app.db` does not hold.

## Trigger cases of 2026-12-21

This pass used the build with `EDEN_VISIBILITY_MEASURE_DELAY_S` and `EDEN_VISIBILITY_MEASURE_DETACH`. Each run set
a delay of 20 s and detach on. The `exec` call returned at once, so Ariel stayed free for the trigger. The test
row belonged to a throwaway forwarder tile, not to a real game. The triggers used FTP and port 7070 only. No
ShadowMountPlus restart ran. The throwaway tile and `env.txt` were removed at the end.

| Case label | Trigger done | `changes` | `resets_to_visible` | `writer_changes` | `read_busy` | `lock_busy` | Restored | Result |
|---|---|---|---|---|---|---|---|---|
| `recreated-tile` | folder renamed away and back over FTP | 0 | 0 | 1 | 0 | 0 | `visible=1`, `code=0` | ok |
| `shadowmountplus-registration` | folder deleted and uploaded again | 0 | 0 | 1 | 0 | 0 | `visible=1`, `code=0` | ok |
| `title-id-reuse` | folder deleted and uploaded again with another `contentId` | 0 | 0 | 1 | 0 | 0 | `visible=1`, `code=0` | ok |
| `forwarder-sweep` | `forwarder.json` pointed to a missing ROM, then the app started over port 7070 | 0 | 0 | 5 | 1 | 1 | `visible=1`, `code=0` | ok |

Findings:

- A removed and recreated tile folder does not reset `visible`. ShadowMountPlus unmounts and mounts the folder again.
  It logs `[CACHE] source removed`, then `[LINK] nullfs mounted`. It writes no `[REG] Installed NEW!` line, and `app.db` keeps the row.
- The cases `shadowmountplus-registration` and `title-id-reuse` did not measure a new registration. A new registration
  needs a title that `app.db` does not hold. The mode needs a row with `visible=1` before the window. The two
  conditions exclude each other for one title. The registration reset stays open for this mode.
- The forwarder sweep is the only trigger that changed the file stamps more than the mode's own write. It removed the
  tile (`writer_changes=5`). It caused one busy read and one busy probe. A writer that retries on busy is enough.
- The mode saw no `locked` result and no `other` result in any case.

Registration value. A second pass registered a title that `app.db` did not hold, with a new title ID. ShadowMountPlus logged
`[REG] Installed NEW!`. A read-only copy of `app.db` showed `visible=1` for both test users in the new row. A tile
that returns under a known title ID gets `[REG] Skip (already present in app.db)` and keeps its row. The row of a
removed tile stays in `app.db`. So a new title starts visible for every user, and the next poll of the filter must hide it.
