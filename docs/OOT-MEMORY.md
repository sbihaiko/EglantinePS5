# Ocarina of Time on a standard PS5: where the 12 GiB pool goes

Status 2026-11-15, branch `zelda-memory` on v1.000.002 (`64dbcde`). Console: standard PS5
(12,224 MiB pool, no Pro memory), firmware 12.00. Game: OoT (0400486024DEC000) v131072, main build
id E0F3CCFAF50065AE4EA01EB5AEB13B1A45DA3348, docked, 1x, Max Resolution and Texture Pool x2
add-ons off, `EDEN_NX2_NO_MESH=1` (without it the first task/mesh draw after the title logo hung
the GPU every time).

## Symptoms

- v1.000.002 as released: the process is killed by the system (no crash report), or SIGSEGV at
  `eboot+0x21e1629` (RADV `begin_subpass`, null attachment), 2–3 minutes in, at the first area
  change after the title.
- With this branch: no SIGSEGV; gameplay is reached and the first outdoor area loads, then the
  pool runs dry and the process is killed (runs 10–12, 1–4 minutes of play).
- Slow motion in gameplay, from two separate causes (see "Frame time" below).

## Accounting near the end of a run (run 11, 2 s `EDEN_NX2_MEM_TRACE` + RADV report)

| Holder | MiB |
|---|---|
| Guest memory held (written 2 MiB slots) | 4,700–5,100 |
| VMA device-local blocks (type 0) | 2,785 blocks / 2,326 allocated |
| – texture cache images (786; 710 MiB GPU-written render targets) | 1,180 |
| – buffer cache | 510 |
| – other VMA allocations (not in either cache's count) | ~640 |
| – block slack (allocated blocks, unused) | ~460 |
| VMA host-visible types (2, 3, 5) | ~190 |
| RADV shaders (p31) | 112 |
| Eden heap | ~1,500 |
| JIT code caches (Switch 2 per-core sizes 160/144/96×4/16×2 MiB) | ~450 held |
| Free | 1–360 |

Run 12 in handheld mode: render targets 690 MiB against 710 docked. Console mode does not change
the game's render target memory.

## Findings

1. **Guest memory barely compresses**: `EDEN_CRAM_COLD` lz4 ratio 0.80–0.83 (MKW 0.27). Packing,
   the lever that let MKW reach races, saves ~17% here; recovery packs 20–80 MiB per call and keeps
   being asked.
2. **Resolution below 1x adds memory**: a rescaled image keeps `original_image` and `scaled_image`
   (`vk_texture_cache.cpp`, `Image::ScaleUp`), and copies between them. 0.5x/0.75x is a cost, not a
   saving.
3. **Low texture-cache limits thrash**: with `EDEN_NX2_TC_*` at 1–1.5 GiB the collector stayed
   aggressive: 2,924 images created, 2,035 deleted, 736 downloaded back to guest memory per 600
   frames. (The pool-based "device usage" reads 5.4–5.7 GB in gameplay against a 4,096 MiB critical
   mark, so the collector is aggressive anyway once the guest is past ~4.5 GB.)
4. **Lost in the move to the in-repo core** (old patch series → `Eglantine/`): 0023 Vulkan OOM
   recovery, 0056 index-buffer span cap, 0059 the GPU-reach hook (`eden_guest_gpu_cached` was
   defined in the service but never called).
5. **Staging**: idle buffers over 32 MiB stayed up to 64 frames (one level swept per frame). One-off
   staging requests of 64–214 MiB happen during loads (`MKW_STAGING_MISS asked=224792640`).
6. **Decode images**: up to 256 MiB of finished transcode images kept 60 frames, with no release
   when the pool is short.
7. **Recovery retried slots that do not pack** on every call (no back-off, unlike the scanner).
8. **The RADV memory report never ran**: it was tied to budget queries the pool-based collector no
   longer makes.
9. **The log lost its last lines**: the file flushed only on Error lines; an app killed by the
   system lost the seconds before.
10. **`EDEN_NX2_TC_LOG`'s 600-frame report did not print in runs 10–11** although the rasterizer
    ticked (the buffer cache's 60-tick line printed) and the switch was set; it did print in run 12.
    `EDEN_NX2_MEM_TRACE=1` (time-based) was reliable. Not chased further.
11. `EDEN_HEAP_SITES_LOST` is cumulative (frees are not subtracted), not live memory.
    `EDEN_HEAP_SITE` stacks do symbolize with `llvm-symbolizer` and the build's `llvm-pie.elf` once
    the stack-scan junk words (sizes such as `400000`, `c04000`) are dropped; no single heap site
    over 96 MiB.

## Frame time (why it plays in slow motion)

- **Memory stalls** (docked runs 10–11): once free memory is near zero, recovery runs on the GPU
  path; the emulator rendered only 3–23 of the game's 60 presents a second, one window of 60
  rasterizer ticks took 136 s, and the app froze before it was killed.
- **CPU-bound guest code** (run 12, ~800 MiB free, no recovery calls): presents average 37–50 ms
  (the game wants 33 ms), the present never waits on the GPU fence (2–66 µs), and render-thread
  pipeline builds are 4–170 ms on first visits. This matches `docs/MKW-TITLE-FPS.md`: the guest's
  code has to run faster; the renderer is not the limit. `EDEN_FASTMEM64=1` was not tried here
  (`docs/FASTMEM64-WINDOW.md` measures it at parity on MKW).

## Changes on the branch

| Commit | Change |
|---|---|
| `bd24db9` | Port of 0023 (VMA OOM recovery through `eden_memory_recover`, up to 3 retries), 0056 (64-bit index span, 128 MiB cap, oversized indexed draws dropped), 0059 (`eden_guest_gpu_cached` called from `DeviceMemoryManager` Map/Unmap and cached-count 0↔1) |
| `1bfa1ab` | `headless/performance.cpp`: RADV per-priority report with every `EDEN_MEMORY_PARTS` line |
| `47889ae` | `logging.cpp`: file backend flushes at least every 2 s |
| `ba0b4aa` | `Framebuffer::CreateFramebuffer` leaves out color targets with no image/view and a depth target with none (the RADV `begin_subpass` null deref at `eboot+0x21e1629` / `0x21e0f48`) |
| `98a4e1c` | Staging: idle buffers over 32 MiB released every frame while the pool is not short; VMA per-type and kept-staging lines at Info |
| `5282174` | Finished decode images dropped while the pool is short; recovery skips a slot that failed to pack for 10 s × 2^n (n ≤ 4) |

Each change was run on the console; together they removed the SIGSEGV and the immediate kills at the
first area change. None of them makes the gameplay fit in the pool.

## BC output per layer batch (2026-12-07)

The first 3D scene load took the driver from 473 MiB to 4049 MiB and left the staging pool with
1 MiB free; the host heap then ran out at the castle. The two 1365x1365x90 ASTC arrays are the
largest single demand: the ASTC-to-BC transcode asked for one 213 MiB BC output buffer (256 MiB in
the pool) for each, live beside the decode image.

The two-pass transcode now encodes one decode batch at a time into one reused scratch buffer, and
copies that batch into its own layers before the next batch overwrites the buffer. The scratch is
the size of one batch (about 12-16 MiB), not of the whole array. A write-after-read barrier orders
the next encode behind the previous copy. Before the first partial copy the image takes one
whole-image layout transition, because `CopyBufferToImage` transitions only the range it copies.

Device-local staging buffers over 16 MiB now also take their exact 16 MiB-rounded size instead of
Eden's next power of two: 213 MiB becomes 224 MiB, not 256 MiB, and 107 MiB becomes 112 MiB, not
128 MiB.

Expected saving at the castle: about 240 MiB of peak for the two outputs, plus about 48 MiB from
the exact sizes. Not measured on the console yet.

## Huge image fail-fast (2026-12-07)

The castle entry asks for a 12288x12288 D16 image. Its allocation fails even after
`RetryAfterRecovery` asks the guest memory service for memory back, so the retries only repeat the
failure. `EDEN_HUGE_IMAGE_FAIL_FAST=1` stops that loop. The allocator does not retry a huge image,
and the texture cache records the request at the address and shape the overlap resolution
produced. Until the pool's largest single free block is larger than the image, a request for that
address and shape gets the cache's no-image answer at once, without an allocation. The record then
clears, so a later request tries once more. The clear rule reads the largest single block, not the
pool's free 2 MiB pieces, because those pieces do not make one allocation fit a fragmented heap.

Huge is the texel count alone: width × height × depth × layers is 32 Mi or more. The rule names
no format, address or game. With the switch on, the session log prints the number of skipped
requests and the number of `RetryAfterRecovery` calls every 600 frames, when either count changes.
One path prints them, so a killed session keeps the last line. Nothing prints with the switch off.

The console session (Ocarina of Time, castle entry) is pending with the owner. This section holds
no counts and no result until that session runs.

## Rendering

- Most outdoor ground renders blue in gameplay (user report, runs 11–12). Not traced. Candidates: ASTC
  kept as BC3 (`astc_textures=full` is a development-build setting), or draws skipped by
  `EDEN_NX2_NO_MESH=1` (the logged skips were 16×16 and 128×128 targets).

## Session of 2026-12-08: the 16 GiB store works, its write path is the bottleneck

Runtime: build `f634d8dc` (CI run 48083242981), `EDEN_SWAP_MIB=16384` in `env.txt`, OoT
(0400486024DEC000), render 1x, output 1080p, frame generation off. The session lasted about 37
minutes and drew 79,610 frames.

| Quantity | Start (t=148,886) | End (t≈151,1xx) |
|---|---|---|
| Pool largest free block | 11,282 MiB | 1–20 MiB, `short=1` |
| Store | 12,235 MiB | 15,909 MiB |
| Guest memory held | 172 MiB | ~2,500 MiB |
| Driver (`radv_ps5_allocated_bytes`) | 0 MiB | 3,965 MiB |

Findings:

1. The driver took 3,428 MiB at the first 3D scene (`t≈149,613`) and stayed near 3,800 MiB. This is
   the 2026-11-15 profile: the game's images and buffers do not fit beside the guest's memory.
2. The store stayed under its 16,384 MiB cap (`full=0`). The raise removed the OOM; no crash
   report was written and the log ends with the normal exit.
3. The swap wrote 3,674 MiB in the session and reused 4,141 MiB already in the store (`found`).
   A found page costs no write.
4. One data write cost 48.7 ms on average (3,400 writes, 1.08 MiB each, about 22 MB/s). One hash
   cost 93 µs per 64 KiB unit (765,170 units, 71 s in total).
5. The swap spent 251 s inside a session of about 2,220 s. The load windows fell to 0.4–0.9 FPS
   with 2–3 s worst frames, and the last report shows 926 waiters.
6. Guest pools: application span 9,809 MiB held about 2,100 MiB; `system_nonsecure` held about
   150 MiB; the four spans total 14,275 MiB.
7. CRAM held 2,733 MiB with 334,274 faults and 11,453 waits; its scanner spent 124 s.

The 48.7 ms per write does not match the flash speed alone. The store's file grows while the
machine's memory is exhausted, so a write may wait on the kernel's writeback. This cause is not
measured yet.

### Two crashes after the session (2026-12-08, 15:56 and 16:03)

The next two runs ended with `VK_ERROR_OUT_OF_DEVICE_MEMORY`. Neither names a missing run, and the
second one had an empty store:

| Run | Ends at | Store | Lines before the failure |
|---|---|---|---|
| 444 s | `CreateBuffer` (allocator:723) | 16,383 of 16,384 MiB, 2,868 slots refused by size | none |
| 152 s | `CreateDescriptorPool` (wrapper:761) | 197 of 15,362 MiB, 0 slots refused | `trim gave back 0 MiB`; `64 MiB in 32 pieces of 2 MiB (no run that long in the pool)`; `CRAM_PACK recover asked=80MiB pool_free=30MiB packed=64MiB idle_blocks=0MiB` |

The second run had 4,232 MiB in its largest free block 10 s before the crash, and the driver took
it during the scene load. The recovery gives nothing back: the trim returns 0, and the CRAM
recovery packs only 2 MiB pieces. The store had room and was not used.

The store's ceiling is the storage's free space: the launch line reads `may hold 15360MiB` with
`EDEN_SWAP_KEEP_FREE_MIB=1024`, so `/data` held 16 GiB free after the 17 GB store was deleted.
That also explains the writes at 48 ms against the design's 5 ms: the file had filled the volume.

Tracked in #18: the allocation that needs one long run. #17 stays for the store-full case.

Next steps:

- Measure the write cost at store sizes 4, 8 and 15 GiB while the pool has room, to separate file
  growth from writeback pressure.
- Try one writer thread that takes the writes off the guest's path, and measure frames during a load.
- The driver at 3.8 GiB stays the largest single holder; the Open items below apply.

## Transfer buffers (2026-12-08)

A session ended with `VK_ERROR_OUT_OF_DEVICE_MEMORY` after 7,096 s. At 6,744 s VMA held 3,911 MiB:
2,756 MiB in 1,458 device-local allocations (2,876 MiB of blocks, so about 120 MiB of block slack),
128 MiB in the stream buffer, and 897 MiB in 16 host-visible transfer buffers. The large transfers
came from two callers: `TextureCache::RefreshContents` (uploads of 64 MiB) and
`TextureCacheRuntime::DownloadStagingBuffer` (downloads of 288 MiB, the write-back of the
12288x12288 D16 image).

`EDEN_HUGE_DEPTH_NO_DOWNLOAD_MIB=<MiB>` (default 0, off) makes a depth image of that guest size or
more not downloadable: the collector drops it with no write-back, and no flush reads it. Not yet
measured on the console.

Three more switches act on the transfer buffers (2026-12-08). Each is off by default, and none is
measured on the console yet. None changes what is drawn: the same bytes reach the same images.

- `EDEN_UPLOAD_CHUNK_MIB=<MiB>` (default 0, off; 4 to 32). `TextureCache::UploadInChunks` splits an
  upload of 64 MiB or more into chunks of 32 MiB of guest memory. With the switch, an upload larger
  than the value goes in chunks of that much guest memory. The eligible images do not change: a 2D
  image that is not sparse, converted, GPU-decoded (ASTC), unbacked or trimmed, and whose layout
  the row plan accepts (one sample, depth 1). A chunk no larger than one stream buffer region
  (8 MiB at 128 MiB; 4 MiB when the buffer arena is on) needs no staging buffer while the ring has
  a free region. Each chunk's buffer is as large as the blocks the chunk touches, so it can be a
  little over the value. Risk: until now only uploads of 64 MiB or more took the row plan
  (`PlanUnswizzleImageRows`); the switch sends every eligible upload over the value through it, on
  one thread and with no `bad_alloc` handler. Compare the picture with the switch off. The log
  does not say why the session's 64 MiB uploads were not chunked, so it is not known whether the
  switch reaches them. The two 1365x1365x90 ASTC arrays are GPU-decoded and stay whole: the
  per-layer path (`AssembleLayers`) does not run the BC transcode, so it is not the same upload.
- `EDEN_STAGING_KEEP_MIB=<MiB>` (default unset, off; 0 is a valid cap; a value that is not a number
  is off). After the frame's sweeps, `StagingBufferPool::TickFrame` lets go of idle staging
  buffers, largest first, until the idle ones of the pool hold at most the value. Only a buffer
  the GPU is done with goes. A buffer in use, or handed out deferred (the 288 MiB download while
  its write-back is pending), stays. The cap is per pool: the buffer cache's upload pool
  (`EDEN_NX2_BUFFER_ARENA`) has its own. Cost: an upload past a stream buffer region makes a new
  buffer when none is kept (the pool's comment gives 0.4 ms to create a 16 MiB one and 1.2 ms for
  its first write on a desktop GPU; not measured on the console). While the pool is short,
  `TickFrame` already lets go of every idle buffer, so the switch acts only before that point. The
  log prints `EDEN_STAGING_KEEP` on the 1st, 2nd, 4th ... frame that let buffers go.
- `EDEN_STREAM_BUFFER_MIB=<MiB>` (default 0, off: 128 MiB; 16 to 128). The stream buffer is one
  allocation for the whole session (VMA type 3). It is a ring of 16 regions, and an upload larger
  than one region takes a staging buffer. At 64 MiB the limit falls from 8 MiB to 4 MiB, so more
  uploads make or reuse staging buffers. Two pools halve the size each when the buffer arena is on.
  The stream buffer is also the last resort of an upload that gets no staging buffer; a smaller one
  holds a smaller upload there. Risk: when a frame streams more than the ring holds, the rest goes
  to staging buffers, so the memory saved can come back there. The volume streamed per frame is
  not measured.

Four more switches (2026-12-08, round 2). Each is off by default. None is compiled or run on the
console yet; no gain is measured.

- `EDEN_ASTC_LAYER_UPLOAD_MIB=<MiB>` (default 0, off; 1 to 32). A GPU-decoded ASTC 2D array whose
  upload is larger than the value goes through the layer path (`TextureCache::UploadLayers`,
  `ASTCDecoderPass::AssembleLayers`) for all of its layers, in groups of at most the value (one
  layer when a layer is larger). No staging request is then as large as the image (57.8 MiB for
  each 1365x1365x90 array). A group of 8 MiB or less needs no staging buffer while the stream
  buffer ring has a free region. The switch acts only where the runtime decodes ASTC to RGBA8
  (`WillUseAcceleratedAstcDecode`), not where it transcodes to BC: it is not known which of the
  two the console's settings select, so the switch may not reach the two arrays. The picture is the
  same by reading (the same shader and bytes, one dispatch per layer and level, the same view
  format); it is not compared on the console. Cost: one image view per layer and level (990 for a
  90-layer, 11-level array), and more dispatches. With the switch on, the layer uploads that exist
  today (arrays of 64 MiB or more) also use the value in place of 32 MiB.
  Each group ends with a submit to the host GPU (the decode's flush), so a 57.8 MiB array at
  the value 8 makes about 8 submits where the whole upload makes one: a stall risk on loads.
  The layer path does not prefault the guest memory as the whole upload does. Sparse, compact,
  trimmed, stored, and background-decoded arrays keep their own paths.
- `EDEN_BUFFER_UPLOAD_CHUNK_MIB=<MiB>` (default 0, off; 1 to 64). `BufferCache::MappedUploadMemory`
  asks for one staging buffer of the whole upload (98 MiB was seen). With the switch, an upload
  larger than the value goes in pieces of the value, each with a staging request of its own. The
  same guest bytes reach the same buffer offsets in the same order, and the reorder decision is
  taken once for the whole upload, as before. Risk: a staging request that fails after the first
  piece leaves the buffer partly uploaded; with the switch off the whole upload fails. A piece no
  larger than a stream buffer region comes from the ring, so its copy takes the stream copy path.
  The pieces of one upload all stay in use until their command buffer is submitted, so the total
  staged memory is the same: the gain is only that no single block of the whole size is needed.
- `EDEN_VMA_BLOCK_MIB=<MiB>` (default 0, off: 16 MiB; 1 to 256). The `preferredLargeHeapBlockSize`
  of the VMA allocator. VMA gives an allocation over half a block memory of its own, so the value
  moves that limit too. A smaller block can fit a fragmented pool (the largest free block was
  about 2 MiB) but makes more driver allocations; the driver's limit on their count is not
  checked. The separate pools keep their block sizes.
- `EDEN_VMA_OWNER_TAGS=1` (default off). Each VMA allocation gets a name: `image-depth`,
  `image-color-target`, `image-storage`, `image-sampled`, `buffer-device`, `buffer-upload`,
  `buffer-download`, `buffer-stream`, `sparse-pages`, `commit-buffer`, `commit-memory`. Each
  "Memory trace" dump (`LogMemoryTrace`) adds a line `Memory trace: owners`, which sums VMA's
  detailed map by type, name and Vulkan usage flags (largest 32, in KiB; `FREE` is block slack).
  Cost: one small heap string per allocation, and one JSON map built per dump. The parser reads the
  field names of VMA 3.3.0's map from memory of that format; if the line shows no owners, the
  format differs.

Not done: the deferred downloads (`DownloadStagingBuffer` requests of 64 MiB) are not split. One
staged buffer holds a whole batch that the flush swizzles later, so a split needs a change of the
batch records. `EDEN_HUGE_DEPTH_NO_DOWNLOAD_MIB` and `EDEN_STAGING_KEEP_MIB` remain the switches
for them.

## Guest code speed (2026-12-08)

The frame takes 37-50 ms and the present does not wait for the GPU. That fact does not say which
thread is the limit: a guest core, the GPU thread, the split's back thread and the Vulkan worker
all run on the CPU. No log of the release build splits the frame between them.

**`EDEN_CPU_FRAME=1`** (default off, PS5 only; `Eglantine/src/common/eden_cpu_frame.h`) prints one
line on stderr about every 5 s:

```
EDEN_CPU_FRAME window_ms=<ms> frames=<n> frame_ms=<ms> core0=<cpu>/<jit>/<runs> ... core5=...
    gpu=<cpu> gpuback=<cpu> vkworker=<cpu> busiest=<thread>:<percent>
```

- `coreN`: the host thread of guest core N. `<cpu>` is its CPU time and `<jit>` the wall time
  inside the JIT, in ms per frame. `<runs>` is the JIT's entries per frame.
- `gpu`, `gpuback`, `vkworker`: the CPU time of those threads in ms per frame.
- `busiest`: the thread with the largest share of one CPU. A thread near 100 limits the frame.
- `-`: no reading in that window. A line describes the window that ended one report earlier.
- `<jit>` above `<cpu>`: the thread was off the CPU inside guest code (a fault that waits, a lock).
- `<cpu>` above `<jit>`: host work outside the JIT (SVCs, services, the scheduler).

The switch is not measured on the console. Its cost with the switch on is two TSC reads for each
JIT entry and one clock read for each thread and report.

How to read the result:

| Result | Meaning | Next step |
|---|---|---|
| A guest core is the busiest, `<jit>` is near `<cpu>` | Guest code is the limit | `EDEN_FASTMEM64=1`; `EDEN_PS5_GUEST45_MASK` |
| A guest core has `<jit>` well above `<cpu>` | The core waits inside guest code | The memory service (faults, pack lock) |
| A guest core has `<cpu>` well above `<jit>` | Host services are the limit | `EDEN_NX2_GUEST_THREAD_STATS=1` names the SVCs and waits |
| `gpuback`, `gpu` or `vkworker` is the busiest | The renderer's CPU work is the limit | `EDEN_NX2_GPU_PROFILE`; `EDEN_PS5_PLACE` |

Facts from the code and from the console logs of 2026-12-08 (build `d64fedb7`):

1. **No unused JIT option was found that is safe without a measurement.** Ocarina of Time runs
   with unsafe CPU on, the direct page table on (`EDEN_JIT_TABLE direct=1`), the four fast paths
   on, 320 MiB code caches, and 600,382 blocks compiled before play (`EDEN_JIT_LIST`). `MakeJit`
   (`arm_dynarmic_64.cpp`) sets the fork's x86-64 code generation options; `compact_block_exits`
   is off on purpose, because block links go through the JitGroup. No change was made there.
2. **`EDEN_FASTMEM64=0` has no recorded reason.** Commit `afce5f34` made the window the default
   for this game and measured 45.4-47.7 FPS against 41.4 through the page table (Kokiri Forest,
   standing). The console's `env.txt` turns it off. Two known costs of the window: a saved
   `fastmem64-sites` list made the first frame take more than 2 minutes, and a touch brings a
   whole 2 MiB slot back instead of one 64 KiB unit (`docs/GUEST-MEMORY-UNITS.md`). The window is
   not measured on this build with the pool short.
3. **Guest cores 4 and 5 run on the SMT siblings of guest cores 0 to 3.** The log shows cores 0-3
   on CPUs 0, 2, 4, 6, cores 4-5 on mask `aa` (CPUs 1, 3, 5, 7), the GPU thread on CPU 8, the back
   on CPU 10, and every other thread on mask `1a00` (CPUs 9, 11, 12). CPUs 9 and 11 are the SMT
   siblings of the GPU thread and of the back. The Vulkan worker shares those three CPUs with the
   shader compilers, the texture decoder and the audio threads. `EDEN_PS5_ONE_CLUSTER=1` was
   measured standing in Kokiri Forest only (40.7-41.3 FPS against 38.3-38.8).
4. **Memory service work on guest cores is small on average.** The six guest cores took 237,175
   unpack events in a log that covers 6,846 s (`EDEN_CRAM_UNPACKERS`): about 35 a second. `EDEN_UNITS` reports
   139 us for one unit. If an unpack costs about that, the total is about 5 ms a second over six
   cores. This is an estimate, and an average: it does not describe a load. The back thread took
   195,049 events, more than any guest core.

A console session must confirm:

- The `EDEN_CPU_FRAME` lines appear, and `frames` agrees with `EDEN_VULKAN_FRAME`.
- The busiest thread in the open field, and during a load.
- `EDEN_FASTMEM64=1` against `0` on this build, with the saved sites list deleted first: FPS, the
  pool's free memory, and `EDEN_UNITS backs`.
- `EDEN_PS5_GUEST45_MASK` without the busiest core's sibling (for example `a8` when core 0 is the
  busiest): FPS against the default `aa`.
- `EDEN_PS5_PLACE=VulkanWorker=12` when `vkworker` is the busiest. The `EDEN_WORKER_PLACED` lines
  show the masks in effect.

## JIT speed switches (2026-12-08, round 2)

Nothing in this section is compiled, run or measured on the console yet. Each switch is off by
default, and off leaves the JIT's configuration as it was.

**`EDEN_JIT_OPT=<comma list>`** (default: not set; PS5 only; `MakeJit` in
`Eglantine/src/core/arm/dynarmic/arm_dynarmic_64.cpp`). 64-bit titles only. Paranoid accuracy
ignores it. With it set, core 0 prints `EDEN_JIT_OPT optimizations=<hex> unsafe=<0|1>
fd_bits=<n> fd_assoc=<0|1>` on stderr, and an unknown word prints `EDEN_JIT_OPT unknown=<word>`.

| Word | Change | Risk when on |
|---|---|---|
| `fd=<bits>` | The fast dispatch table has 2^bits entries, 12 to 20 (16 without the word) | No guest-visible change. Host memory: 4 MiB a core at 18, 16 MiB a core at 20. Where that memory comes from is not checked |
| `fd_direct` | The fast dispatch table is direct-mapped, not 4-way set associative | No guest-visible change. More conflicts between targets, so it can be slower |
| `ignore_fpcr` | `Unsafe_IgnoreStandardFPCRValue`; no accuracy turns it on for 64-bit titles | A conversion can round with the wrong mode. Expected gain is near zero: the x64 backend reads the flag only where an instruction's rounding mode differs from the FPCR's. Not checked for every A64 instruction |
| `unfuse_fma`, `reduced_fp`, `inaccurate_nan` | The unsafe option of that name, whatever the accuracy | Floating-point results differ in the last bits or in NaN handling |
| `ignore_monitor` | `Unsafe_IgnoreGlobalMonitor`, whatever the accuracy | An exclusive store does not check the other cores: guest lock-free code can lose an update |

The last four words change nothing for Ocarina of Time while it runs with unsafe CPU on: that
accuracy turns all four on. Auto accuracy has `unfuse_fma` and `ignore_monitor` only.
No word can write outside the guest's own accesses; none needs a verify mode.

Candidates read and found already on for the PS5 build (no switch added): block linking, the
return stack buffer (32 entries, the most the JIT state holds), fast dispatch, get/set
elimination, constant propagation, the other IR passes, exclusive accesses in line
(`EDEN_INLINE_EXCLUSIVES`, a build option, default on), and the misalignment check on page
boundaries only.

Candidate rejected: `detect_misaligned_access_via_page_table = 0`. It saves one fused
test-and-branch for each access. An access that crosses a page would then read or write the host
bytes after the first page, which belong to another guest page only when the two are mapped in
line. The memory service does not promise that, so the change can damage guest memory with no
sign, and no verify mode exists.

Switches that exist already and bear on guest code speed: `EDEN_PS5_CODE_CACHE_MIB` (64 to 336),
`EDEN_JIT_LAZY_CACHE`, `EDEN_JIT_FAST_PATHS`, `EDEN_JIT_PAGE_REUSE`, `EDEN_JIT_TABLE`,
`EDEN_JIT_CHECKBIT_FLAGS`, `EDEN_JIT_FCMP_ADC`, `EDEN_JIT_LIGHT_DMB`,
`EDEN_JIT_FRAME_ONCE`, `EDEN_NX2_CNTPCT_PAUSE`, `EDEN_NX2_IDLE_SPIN_US`, `EDEN_FASTMEM64`,
`EDEN_FASTMEM64_STRICT_PIECES`, `EDEN_PS5_GUEST45_MASK`, `EDEN_PS5_ONE_CLUSTER`, `EDEN_PS5_PLACE`.

**Host work for each JIT entry** (`PhysicalCore::RunThread`, `ArmDynarmic64::RunThread`), with
every diagnostic switch off, read on 2026-12-08:

- `m_guard` (a `std::mutex`) is locked and unlocked twice, in `EnterContext` and `ExitContext`.
  `Interrupt` needs it. Whether an uncontended lock enters the kernel on the console is not checked.
- `LockThread` and `UnlockThread` are empty for the JIT.
- `Causal::JitPercent`, `Causal::SvcNs`, `Nx2ThreadStats::g_enabled`, `CpuFrame::RunBegin` and
  `RunEnd`, and `StutterTrace::Enabled` are each one test of a value read once.
- `ClearExclusiveState` is one store.

No change was made. `<runs>` in the `EDEN_CPU_FRAME` line gives the entries per frame; the two
lock pairs matter only if that number is in the thousands.

**`EDEN_FASTMEM64` for this title.** The build turns the window on for Ocarina of Time
(`headless/main.cpp`), and the console's `env.txt` turns it off. With the swap service the window
costs memory: once the window asked for a slot (`window_seen`), a touch of a slot in 64 KiB units
brings the whole 2 MiB slot back (`UnpackSlot`), a slot goes to the store whole (`SwapOutSlot`),
and `EDEN_SWAP_MEMO` does not cover it. Each slot back needs one free 2 MiB block, and the pool's
largest free block was about 2 MiB at the crash. That is a reason to keep `0` while the pool is
short; it is a deduction from the code, not a recorded decision.

For `EDEN_FASTMEM64=1` to be tried with the swap service, these must hold:

1. Every change of a slot's block or protection drops the slot's aliases first, under the slot's
   lock. `DropSlotAliases` has 10 call sites in `src/guest_memory_service.inc`.
2. No alias is made for an Idle or Packed slot. `AliasGuestSlot` asks for a promotion instead.
3. The pool has free 2 MiB blocks (see `EDEN_SWAP_KEEPER_RUN_MIB`), or each touch of a unit waits
   for one.
4. The saved `fastmem64-sites` list is deleted before the first session of a new build.

Points 1 and 2 were read at `AliasGuestSlot` and at the list of call sites only. `AliasGuestPage`
and the unit paths were not audited, so no guard was added and none is proven missing. A stale
alias would not be silent in one case only: `VoidWindowRegion` aborts when it cannot void a region.

**Order to test** (one change in each session, `EDEN_CPU_FRAME=1` on, the same place and camera):

| # | Session | Expected gain | Risk |
|---|---|---|---|
| 1 | Baseline; `python3 tools/check-cpu-frame.py stderr.log` | Names the busiest thread | None |
| 2 | `EDEN_JIT_OPT=fd=18` | Unknown; helps only if indirect branches miss the table | Memory only |
| 3 | `EDEN_JIT_OPT=fd_direct` | Unknown; can be negative | None |
| 4 | `EDEN_PS5_GUEST45_MASK` without the busiest core's sibling | Unknown | None |
| 5 | `EDEN_FASTMEM64=1`, with `EDEN_SWAP_KEEPER_RUN_MIB` set and the sites list deleted | The largest on record: 45-47 FPS against 41, standing, older build | Memory: whole slots come back; can bring the out-of-memory crash sooner |
| 6 | `EDEN_JIT_OPT=ignore_fpcr` | Near zero | Wrong rounding |

Sessions 2 to 6 are worth their time only if session 1 names a guest core with `<jit>` near
`<cpu>`. `tools/check-cpu-frame.py` prints `jit/cpu` for each core.

## Slow store writes when the pool is empty (2026-12-08, read from the code)

The session's `EDEN_SWAP_TIME` lines show `data_write_ms / data_writes` rise from 7 to 24 ms a
write to 120 to 630 ms a write once the pool is empty. `index_write_ms` stays at a few ms.

What the code rules out:

- The `data_write` stage times only `SwapWriteAt` on `store.bin` (`SwapAppend`): one `pwrite` loop
  of about 1 MiB. No allocation, no lock, and no index write is inside the timer.
- `store.bin` is opened `O_RDWR | O_CREAT`, without `O_SYNC`. The only `fsync` is on the `started`
  file at the store's start.
- The wait for `pack_mutex` is not in the stage. It is `pack_wait_max_us`.
- The index write is a stage of its own, and with `EDEN_SWAP_INDEX_BATCH=1` it is one write a call.

So the time passes inside the kernel's `pwrite`. The cause there is not known. Two hypotheses, not
checked: the kernel holds a buffered write back while the system is short of memory or has many
dirty buffers; or the store's file grows with each append in that session (`store` equals
`written`), while a store that started over keeps its length and its appends write over blocks it
has. No switch was added: there is no clear fix without a measurement on the console.

## Open

- ~640 MiB of VMA allocations not counted by either cache, and ~460 MiB of block slack in 16 MiB
  blocks. Per-allocation tagging would say which (image alignment/padding, descriptor buffers,
  scratch and stream buffers are the candidates).
- JIT: per-core caches for Switch 2 hold ~450 MiB; capping them costs recompiles.
- Guest code speed for the 33 ms frame: see "Guest code speed (2026-12-08)" and "JIT speed
  switches (2026-12-08, round 2)". `EDEN_JIT_OPT` is not measured; `EDEN_CPU_FRAME=1` must name
  the limiting thread first.
- Guest code speed for the 33 ms frame: see "Guest code speed (2026-12-08)". No speed change is
  made yet; `EDEN_CPU_FRAME=1` must name the limiting thread first.

## Failure path, round 2 (2026-12-08)

Four changes in `src/guest_memory_service.inc`, none measured on the console. Rows in
`docs/GUEST-MEMORY-SWAP.md`.

- `EDEN_SWAP_RECOVER_RUN_ADJACENT=1`: a failed driver allocation's request orders its candidates
  toward one run of the size asked (the keeper's `RunFirst`, with a free map of its own).
- `EDEN_SWAP_KEEPER_RUN_MIB` above `EDEN_CRAM_KEEP_FREE_MIB` now has an effect: the keeper no
  longer returns once the largest free block reaches the mark.
- `EDEN_SWAP_KEEPER_RUN_ADJACENT`: a keeper that may not write leaves out the candidates known
  to give nothing without a write.
- `EDEN_SWAP_LAST_RESORT_OWN_S=<s>`: the answer to `candidates=0` with 720 Own slots held. The
  request takes slots unwritten for that long at once. A slow frame is accepted in place of
  `VK_ERROR_OUT_OF_DEVICE_MEMORY`. Suggested first value: 30, with
  `EDEN_SWAP_LAST_RESORT_PROBE_S` as before.
