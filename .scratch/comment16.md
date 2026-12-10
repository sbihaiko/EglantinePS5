## Review fixes at `8b9ac2750556c10040be6368716f3b2c67dfebd2`

Gate: `CI GATE PASSED 8b9ac2750556c10040be6368716f3b2c67dfebd2 run 48441935314`, exit 0.
Host checks at this head: `python3 -B tools/check-staging-keep.py` PASS, `python3 -B tools/check-pipeline-fail-memo.py` PASS, `python3 -B tools/test_check_cpu_frame.py` 6 tests OK.

### RED, before the fix

`tools/check-pipeline-fail-memo.py`, `EDEN_PIPELINE_FAIL_MEMO=1` case:

```
Assertion failed: (DropLineNamed()), function main, file check.cpp, line 139.
```

The drop wrote only the existing stderr line `EDEN_PIPELINE_FAIL_MEMO pipeline=...`; no LOG line named the reason.

`tools/check-staging-keep.py`, new `two` case (two pools, the buffer arena):

```
Staging keep: two pools do not each start their own frame count
```

The run wrote one `(1 frames,` line, not two: the `static std::atomic` counters were shared process-wide.

The `eden_cpu_frame.h` item had no automated RED: the header is x86-only (`x86intrin.h`), and this Mac is arm64. In the old code `Append` returned `void` and set `used` to `vsnprintf`'s return, so a cut was silent and the next call returned early.

### Blocking: the memo now names Eden's drop decision

Fixed inside the existing `EDEN_PIPELINE_FAIL_MEMO` path (default off), so it needs no new switch:

- `MakePipeline` records the create info's stage flags and whether a vertex or mesh stage held a non-null module (`Eglantine/src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp:3382`).
- `RecoverForPipelineRetry` passes both to `RememberFailedPipeline` (`Eglantine/src/video_core/renderer_vulkan/pipeline_build_failure.h:120`).
- A newly remembered key writes one `LOG_ERROR` line: the key, the stage flags, "a/no vertex shader module", the driver's guard line `vertex stage without a shader`, and `binaries[MESA_SHADER_VERTEX] is null` (`Eglantine/src/video_core/renderer_vulkan/pipeline_build_failure.cpp:89`). The stderr memo line is unchanged.
- The reviewer's repro now passes: both `grep` commands exit 0 at the head above.

The RADV guard itself is driver-side and cannot be built on this Mac. The branch does not change it. The memo is the "Eden drops them by its own decision with one log line" that the issue allows, and it stays behind the default-off switch.

Acceptance criterion `A comment with the evidence from a console run is in the issue` is still open. A console session belongs to the owner, and none ran here. This is the one criterion this branch cannot meet by itself.

### Debt items

1. Staging counters: fixed. The four counters are per-pool members, not function statics (`Eglantine/src/video_core/renderer_vulkan/vk_staging_buffer_pool.h:150`), and `TickFrame` increments them (`Eglantine/src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp:344`). GREEN: the `two` case passes; each pool writes its own `(1 frames,` line.
2. `Append` truncation: fixed. `LineSize = 1024` carries the worst-case note (`Eglantine/src/common/eden_cpu_frame.h:113`). `Append` returns `bool`, clamps `used` to `size - 1`, and the report prints `EDEN_CPU_FRAME_LINE_TRUNCATED dropped_fields=1` when a field is cut (`Eglantine/src/common/eden_cpu_frame.h:120`). GREEN: an x86 `-fsyntax-only` compile passes, and a scratch truncation test under `arch -x86_64` exits 0. No repo host check compiles this header on arm64.
3. `RunFirst`/`pack_mutex` comment: fixed. The comment now states that both callers (the keeper branch and the recover-run branch of `RecoverMemory`) hold `pack_mutex` (`src/guest_memory_service.inc:4729`). No code change was needed; the reviewer's own reading agrees the current code is race-free.
4. `docs/OOT-MEMORY.md` duplicate `Open` bullet: fixed. The duplicate was deleted; the `EDEN_JIT_OPT` bullet remains.

### Two findings are wrong

- `buffer_cache.h:MappedUploadMemory` "once per piece": wrong. The `emplace_back` sits outside the chunk loop and runs once per `BufferCopy` with `size >= 256_KiB` (`Eglantine/src/video_core/buffer_cache/buffer_cache.h:4437`). The chunk loop starts at `Eglantine/src/video_core/buffer_cache/buffer_cache.h:4442` and never touches `uploaded_buffer_ranges`. The non-chunk path has the same one-per-copy granularity (`Eglantine/src/video_core/buffer_cache/buffer_cache.h:4467`). A 98 MiB upload with a 4 MiB chunk appends one entry per copy, not about 25.
- `tools/check-staging-keep.py` "does not compile": wrong. `between` returns `text[start:text.index(last, start)]`, which excludes the last delimiter (`tools/check-staging-keep.py:44`), so `switches` ends before `size_t GetStreamBufferSize(`. No `size_t GetStreamBufferSize(void StagingBufferPool::FreeDeferred` concatenation exists. The script compiles and passes at this head, as the output above shows.

### Checklist notes

- `docs/adr` does not exist in this repository, so no ADR rewrite was needed.
- `scripts/checks/` does not exist, so `verify_adr_refs.py`, `verify_adr_citations.py` and `verify_adr_index.py` were not run.
- No acceptance criterion was edited. The console-evidence criterion stays open, as above.
- Commits carry `Refs #16`; none says Closes.
- Provisional decisions: the per-process drop stays behind the default-off memo switch (reversible by unsetting it). The same-tree retry commit `8b9ac27` follows the gate run `48441433516` that shared-slot contention cancelled; the repo's own precedent is `11bf84bc`. Its tree equals the tree of `2bb16f2e`.
