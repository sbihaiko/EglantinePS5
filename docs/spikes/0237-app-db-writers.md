# app.db writers and registration reset (spike 5 of spec #195, issue #237)

This spike finds three facts on the console. It finds which component writes `app.db` in each case.
It finds whether a registration resets the `visible` value of a tile. It finds how SQLite locking
behaves while the live writers run. The spike uses one test row. It restores that row at the end.

**Current status.** The measurement mode exists. Its host check runs in CI. The baseline case ran on the
console on 2026-12-21 (firmware 11.20). The trigger cases are not measured yet. Their result slots read
`pending owner console run`. The section "Console run of 2026-12-21" below says why. The console run
belongs to the owner.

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
2. Set the switches in the table above in `/data/eglantineps5/env.txt`. Use `EDEN_VISIBILITY_MEASURE_CASE=baseline` for the first run.
3. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`. Do not use `hbldr`.
4. Start the trigger for the case within the first 30 seconds of the window. Record the wall-clock time of the trigger. The `baseline` case has no trigger.
5. Wait until the payload exits. The window is 60 seconds. Exit code `0` means the row was restored.
6. Pull `visibility-measure.log` and `visibility-write.log` from `/data/eglantineps5/tile-filter` with FTP.
   Keep both files private. They hold the table suffix of a real user. Do not commit them or attach them to an issue.
7. Copy only the result values into the slots below. Do not copy the user suffix, the title ID or any path.
8. Set `EDEN_TILE_FILTER=0`. Remove `EDEN_VISIBILITY_MEASURE` and `EDEN_VISIBILITY_WRITE` from `env.txt`.
9. Repeat from step 1 for the next case.

## Results

Fill one row for each case. Use the summary line from `visibility-measure.log`.

### Writer per case

| Case label | Trigger | Stamp change at (ms) | Trigger time | Writer named | Result |
|---|---|---|---|---|---|
| `baseline` | none | only the mode's own write (`writer_changes=1`) | not applicable | none | pass |
| `shadowmountplus-registration` | ShadowMountPlus registration | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `forwarder-sweep` | EglantinePS5 forwarder sweep | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `recreated-tile` | recreated tile | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `title-id-reuse` | title ID reuse | pending owner console run | pending owner console run | pending owner console run | pending owner console run |

### Registration reset of `visible`

| Case label | `changes` | `resets_to_visible` | Reset seen at (ms) | Result |
|---|---|---|---|---|
| `baseline` | 0 | 0 | not applicable | pass |
| `shadowmountplus-registration` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `forwarder-sweep` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `recreated-tile` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `title-id-reuse` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |

### SQLite locking behaviour

| Case label | `read_busy` | `read_locked` | `read_other` | `lock_probes` | `lock_ok` | `lock_busy` | `lock_locked` | Result |
|---|---|---|---|---|---|---|---|---|
| `baseline` | 0 | 0 | 0 | 60 | 60 | 0 | 0 | pass |
| `shadowmountplus-registration` | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `forwarder-sweep` | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `recreated-tile` | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `title-id-reuse` | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run | pending owner console run |

### Restored row value

| Case label | `restored visible` | `restored code` | Final `result` line | Result |
|---|---|---|---|---|
| `baseline` | 1 | 0 | `result=ok` | pass |
| `shadowmountplus-registration` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `forwarder-sweep` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `recreated-tile` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |
| `title-id-reuse` | pending owner console run | pending owner console run | pending owner console run | pending owner console run |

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
