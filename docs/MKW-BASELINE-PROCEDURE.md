# Mario Kart World race baseline: procedure and telemetry

Parent spec: #261. Issue: #262. This document defines the baseline. No console session has run
for it yet. The owner runs the sessions; the numbers go in one comment on #261.

## Fixed race and settings

- Race: [owner fills: cup, track, laps, character, vehicle, difficulty].
- Build: the current build of the branch under test, with no candidate. Record its commit.
- Settings (assumption, from `docs/MKW-BENCHMARK.md`): Vulkan, 0.5x resolution, 1080p at 60 Hz,
  console defaults otherwise. [owner confirms or corrects.]
- Log filter: `EDEN_LOG_FILTER=*:Warning Render.Vulkan:Info`, as `tools/mkw-bench-console.py` sets it.
- Enable the new capture for every session: `EDEN_FRAME_HIST=1` as a line of the game's `env.txt`
  (as `docs/MKW-BENCHMARK.md` describes for variants). Default is off.
- Cache states. A cold session clears the shader and pipeline caches before launch. A warm session
  keeps them. [owner names the cache folders on the console.]
- Swap store. Neither state clears it. A session starts with the store that earlier sessions left.
  Open owner decision: does a cold session also clear the swap store? Until the owner decides, the
  cold and warm runs differ in shader and pipeline caches only.

## Telemetry

Each number comes from one line. Fields are read as printed; no field is renamed or reordered.

| Metric | Source (file, line, field) | Method | Status |
|---|---|---|---|
| Mean FPS | `EDEN_VULKAN_FRAME` (stdout), `frames=` and `seconds=` | Sum `frames`, divide by sum `seconds`, over windows after the intro | Source exists |
| 99th-percentile frame time | `EDEN_FRAME_HIST` (stdout), `p99_ms=` | Median of the `p99_ms` values of the windows after the intro | New capture (this change) |
| Share of frames above 50 ms | `EDEN_FRAME_HIST`, `over50=` and `frames=` | Sum `over50`, divide by sum `frames`, over the same windows | New capture (this change) |
| Peak memory (guest) | `EDEN_MEMORY` (stderr.log), `the guest's memory holds N MiB` | Maximum N over the run; written every 10 s | Source exists |
| Peak memory (device) | `MKW_GC` (eden_log.txt), `usage=N` in bytes, divided by 2^20 | Maximum over the run | Not emitted by this tree; the bench tool reads it. Owner confirms the line appears |
| Peak swap | `EDEN_SWAP now` (log files), `store=NMiB` | Maximum N over the run. `store=` is the size of the swap store's slots, which include slots from earlier sessions; it is not the guest memory packed out (`out=`) | Source exists |
| Shader-build stall time | `Runtime pipelines in the last 10 s:` (log files), `N built, X ms on the GPU thread` (`ReportRuntimePipeline`, `vk_pipeline_cache.cpp`) | Sum of X over the run, intro included | Source exists; logged every 10 s |

`EDEN_FRAME_HIST` fields:

- `frames`: presentation intervals in the window.
- `over50`: intervals above 50 ms (strictly greater).
- `p50_ms`, `p99_ms`: nearest-rank percentiles of the window's intervals.
- `max_ms`: the longest interval in the window.

The window is 5 seconds, the same as `EDEN_VULKAN_FRAME`. Each interval counts from the previous
presented frame. The first interval of a window is the gap from the last frame of the previous
window. Intervals during the loading screen count too, so read only the windows after the intro.

The run-level p99 takes the median of window p99 values. This method is provisional. It does not
equal the p99 of all frames of the run. A run-level p99 from all frames needs a raw dump, which
this change does not add.

## Procedure

1. Start from the current build. Note its commit and the settings above.
2. Run one unmeasured priming session. It fills the shader and pipeline caches.
3. Run five measured sessions of the current build with no candidate, in this order: warm, cold,
   warm, cold, warm. Keep the race and settings fixed.
4. A cold session clears the shader and pipeline caches before launch. A warm session keeps them.
   Enter each session in its own row, with its cache state in the Cache column.
5. In each session, start the measurement after the intro, at the 800th presented frame, as
   `tools/mkw-bench-console.py` does. Measure for 240 seconds (assumption, as in
   `docs/MKW-BENCHMARK.md`).
6. After each session, copy `heap.log`, `stderr.log` and `eden_log.txt` into one folder for that
   session. Run the summary tool on the folders (see below). Enter its values in the results table.
7. Run the transition and soak sessions in a separate tool invocation. Their values stay out of the
   noise band.

The summary tool reads the copied logs and prints the metrics and the noise band as JSON:

    python3 tools/summarize-mkw-baseline.py --skip-windows 1 \
      --run warm:RUNS/run-1 --run cold:RUNS/run-2 --run warm:RUNS/run-3 ...

`--skip-windows 1` drops the first frame window of each run. The owner checks, in the first
session, that this window ends before the measurement starts (step 5). Set the count again if it
does not. A metric with no source line prints as `null`. Leave that cell empty in the results table.
The shader-build stall sums the whole run, intro included, because its lines carry no frame count.

## Noise band

Use the warm sessions only. The order above gives three of them. The tool prints the band per
cache state. For each metric:

1. Take the values of the warm sessions.
2. The band runs from the lowest to the highest value.
3. A later build counts as a change only when its value sits outside the band.

The band is provisional. Three samples give a wide band. More warm sessions narrow it. The cold
band is printed apart, for information only.

## Transition run

One session that goes through the full cycle:

1. Start at the menu.
2. Start the first race.
3. Finish the race and open the results screen.
4. Start a second race.

Record the time of each step in the notes column. Read `EDEN_VULKAN_FRAME` and `EDEN_FRAME_HIST`
for each part. Record any crash, its time since launch, and the last log line before it.

## Soak

One session of at least 30 minutes, in one race sequence. Record `EDEN_VULKAN_FRAME` for each
window, and the peak guest memory and peak swap at the end. Record any crash with its time since
launch.

## Results

Fill one row per session. Leave a cell empty when the source is a gap.

| Session | Date | Build commit | Cache (C/W) | Mean FPS | p99 frame ms (median of windows) | Share > 50 ms | Peak guest memory MiB | Peak swap MiB | Shader stall ms | Notes |
|---|---|---|---|---|---|---|---|---|---|---|
| Run 1 | | | | | | | | | | |
| Run 2 | | | | | | | | | | |
| Run 3 | | | | | | | | | | |
| Run 4 | | | | | | | | | | |
| Run 5 | | | | | | | | | | |
| Transition | | | | | | | | | | |
| Soak (30 min) | | | | | | | | | | |

Noise band (warm runs only): mean FPS [ ] to [ ]; p99 [ ] to [ ]; share > 50 ms [ ] to [ ];
peak guest memory [ ] to [ ]; peak swap [ ] to [ ].

Post one comment on #261 with the results table, the noise band line, and the transition and soak
rows. Name each gap, such as the device memory, in the comment. The shader-build stall counts only
the 10 s lines the run printed, so its last part is not counted. Name that limit in the comment.
