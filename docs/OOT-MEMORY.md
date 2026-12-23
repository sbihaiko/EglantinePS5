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

`EDEN_SPARSE_LAYER_ROWS=1` (default off; any other value is off). It is read once when the texture
cache is built. A bound sparse layer of 64 MiB or more, uploaded alone by `TextureCache::UploadLayers`,
goes through `TextureCache::UploadRows` in bounded rows of 32 MiB of guest memory, or in chunks of
the `EDEN_UPLOAD_CHUNK_MIB` value when that switch is set. Each row run ends in its own staging
upload, and the refresh site (`RefreshSparseLayers`) still inserts the one upload barrier after the
layer. The mip chain and the bytes that reach the image do not change. The eligible layers are
those of a sparse-layers image that is not sparse, converted or trimmed, and whose layout the row
plan accepts. Other layers keep the single-buffer path. Not measured on the console; no speed gain is
claimed. The keep-or-drop decision waits for the baseline of #262, in #267.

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

## Round 3 switches (2026-12-08)

Five changes from the code review. Every switch is off by default. Nothing here is compiled by CI yet or measured on the console.

### Queue submissions: two switches and their attribution

Measured before this round, on the console, in the world: the driver logs 2,116 submissions a second, about 70 a frame at 30 FPS. Menus make 301 a second. Each submission costs about 50 microseconds on VulkanWorker and a full state rebind on GPUBack.

Nothing in this section is measured. The code was not compiled locally; CI compiles it. A second agent reviewed the change by reading and found no defect.

#### Switches

| Switch | Default | What it does | Risk |
| --- | --- | --- | --- |
| `EDEN_NX2_IDLE_FLUSH_US=<us>` | unset = 100 | Sets the age the last submission must have before a draw or dispatch submits recorded work to an idle GPU. The same value spaces the checks while the GPU is busy. `0` turns the rule off. Range: 1 to 10000000. | A larger value, or `0`, sends work to the GPU later. The front's command list reads and the fence-delayed semaphore releases can wait longer. A value under 100 makes more submissions. |
| `EDEN_NX2_DMA_DEFER=1` | unset or `0` = off | A DMA clear or copy that copied command list pages leaves its submission to the deferred flush. It defers only while the last submission is younger than `EDEN_NX2_FENCE_FLUSH_US` (default 500). | The front's read of that list waits for the back to submit, between two ring entries or when the back goes idle. Before, the GPU had the copy at once. |
| `EDEN_NX2_SUBMIT_OWNER=0` | unset = on; `0` = off | With the split GPU thread, a thread other than the back asks the back to submit a tick it waits for, and waits until the back dispatches it. `IsSubmitted` follows dispatched ticks. `0` restores the old path: the waiting thread submits itself, and `IsSubmitted` follows allocated ticks. | Not measured on the console. The Deku Tree A/B is open. Without the switch, a wait from the fencing or present thread can wedge the GPU or lose the device. |

Each switch is read once. A switch that is on prints one stderr line with its name and value.

- `EDEN_NX2_IDLE_FLUSH_US` prints its line at the first draw that reaches the rule, not at startup. The rule runs only with native tiling.
- A value of `EDEN_NX2_IDLE_FLUSH_US` that is not a number in the range is ignored, and stderr says so.
- `EDEN_NX2_IDLE_FLUSH_US=0` means "never". `EDEN_NX2_FENCE_FLUSH_US=0` means "submit at once". The two zeros are not the same.
- `EDEN_NX2_DMA_DEFER` prints its line when the rasterizer is made. A value that is not a non-zero integer is off and prints nothing.

`EDEN_NX2_DMA_DEFER` does nothing in three cases: the split GPU thread is off, `EDEN_NX2_FENCE_FLUSH_US=0`, or the title makes no DMA onto a command list page.

Why the deferred DMA flush is safe: the flush exists only for the copies of command list pages. Their one reader is the front. The front never assumes the copy's tick is submitted; it asks the back for the submission. A dispatch's list copies already use this path.

#### Attribution with `EDEN_NX2_GPU_PROFILE`

The profile is on when the variable is set to any value. The 10 s report now tells these apart:

- `Submits N/s at vk_rasterizer.cpp:<line> (draw budget)`, `(pass boundary)`, `(idle GPU)`, `(descriptor ring)`: the rules of `FlushWork`.
- `Submits N/s at <caller> (idle hook)`, `(query flush)`, `(fence wait)`: who submitted deferred work.
- `Submits N/s at <caller> (wait)`: who waited for a tick that was not submitted. The swapchain's wait shows at `vk_scheduler.h`.
- `Submits N/s at vk_rasterizer.cpp:<line> (DMA clear)`, `(DMA copy)`.
- `Flushes deferred N/s at <caller>`: the flushes each caller left to a later submission.

The `Render pass ends` lines of the deferred flush and of the wait also show the caller now.

The report lists the 16 busiest sites of each kind, as before. The profile costs CPU on the GPU threads (docs/MKW-TITLE-FPS.md): do not read final frame rates with it on.

#### Not measured

- Which rule makes the 2,116 submissions a second.
- The effect of any `EDEN_NX2_IDLE_FLUSH_US` value on submissions, waits, or FPS in Ocarina of Time. The 50, 100, and 200 comparison in the code is from Mario Kart World.
- How many DMA submissions Ocarina of Time makes. The count can be zero.
- The wait `EDEN_NX2_DMA_DEFER=1` adds to the front's list reads.

#### Not done

- The idle hook is one cause. The report does not tell "the back went idle" from "another thread asked". That split needs a change in the back loop (gpu_split.cpp).
- No CI check covers the two switches. The stub harness that exercised them stayed out of the tree.

#### Order to test

Use the same place in the world for every run. Change one switch at a time.

1. Run with `EDEN_NX2_GPU_PROFILE=1` only. Read the `Submits` lines and the `Scheduler per second` line. This run decides the next steps.
2. If `(idle GPU)` is a large share: test `EDEN_NX2_IDLE_FLUSH_US=250`, then `500`, then `1000`, then `0`. Watch the submissions, the `list GPU wait` and `GPU waits by zone` entries, and GPUBack's time per frame.
3. If `(DMA clear)` or `(DMA copy)` is a visible share: test `EDEN_NX2_DMA_DEFER=1`. The DMA lines must drop, and `Flushes deferred` must show the DMA sites. Watch `list submit wait`.
4. If `(draw budget)` leads: test the existing `EDEN_NX2_FLUSH_DRAWS`. If `(idle hook)` or the fence sites lead: test the existing `EDEN_NX2_FENCE_FLUSH_US`.
5. Measure FPS for each candidate again with the profile off.
6. Test the best values together.

### Queue submissions by call site and the delayed-fence kick (issue #115, 2026-12-13)

In Hyrule Castle GPUBack limits the frame. radv/ps5 shows about 2,400 queue submissions a second, about 150 a frame. Their suspend, AGC, claim, copy, and flush cost about 230 ms a second, about 30% of GPUBack. Two switches are new. Both are off by default. CI compiles this change and runs the host test. The console measurement is pending for the owner: no console session has run it.

#### Switches

| Switch | Default | What it does | Risk |
| --- | --- | --- | --- |
| `EDEN_NX2_SUBMIT_SITES=1` | unset or `0` = off | Counts submissions (`Scheduler::Flush`), finishes (`Scheduler::Finish`), and deferred flushes (`Scheduler::DeferFlush`) by call site and cause. Prints them to stderr every 5 s. Needs no `EDEN_NX2_GPU_PROFILE`. | One lock and a short search per submission. |
| `EDEN_NX2_FENCE_KICK_DEFER=1` | unset or `0` = off | A fence delayed by setting (a query report that asks for a fence, or High GPU accuracy) does not submit at once. The fence waits for the flush window (`EDEN_NX2_FENCE_FLUSH_US`), the idle hook, or the fencing thread's request. | A query report or a delayed syncpoint can arrive later, up to the end of the back's current ring entry. |

Each switch is read once. A switch that is on prints one stderr line with its name and value. `EDEN_NX2_SUBMIT_SITES` prints its line at the first submission. `EDEN_NX2_FENCE_KICK_DEFER` prints its line at the first delayed fence.

`EDEN_NX2_SUBMIT_SITES` prints one report every 5 s. The report is formatted into one buffer and written to stderr once:

```
EDEN_SUBMIT_SITES window_ms=<ms> frames=<n> submits=<n> finishes=<n> per_frame=<rate> deferred=<n> with_upload=<n> queue_submits=<n> sites_dropped=<n>
EDEN_SUBMIT_SITE kind=<submit|finish|deferred> per_s=<rate> per_frame=<rate> count=<n> site=<file:line> cause=<cause>
EDEN_SUBMIT_SITE kind=other per_s=<rate> per_frame=<rate> count=<n> sites=<n>
```

- `frames` counts the frames presented in the window, at the same point as `EDEN_CPU_FRAME`. It does not need `EDEN_CPU_FRAME`.
- `per_frame` is the count divided by `frames`. On the total line it is `(submits + finishes) / frames`. It is `-` when the window presented no frame.
- The report prints the 16 largest sites. The `kind=other` line adds up the rest.
- `with_upload` counts the submissions that carry the upload command buffer too. Compare Eden's count with the radv/ps5 `count`.
- `queue_submits` counts the `vkQueueSubmit` calls that returned `VK_SUCCESS` on the Vulkan worker. The worker runs behind the recording thread, so this count can lag `submits + finishes` by a few submissions.
- The table holds 64 sites. `sites_dropped` counts the events of the sites after the 64th. The total line and the kind totals still count them; only their own lines are missing.
- The key uses the pointer of the file name. One file can show on two lines.
- The present manager's `vkQueueSubmit` calls are not counted.
- A `deferred` line has the cause of its caller when the caller gives one: `fence queue` (`InnerFence::Queue`), `DMA clear`, `DMA copy`, and, with `EDEN_NX2_FENCE_KICK_DEFER=1`, `fence kick (query report)` and `fence kick (setting)`. The other deferred lines show `-`.

With `EDEN_NX2_SUBMIT_SITES=1` or `EDEN_NX2_FENCE_KICK_DEFER=1` on, the fence path has new causes, in this report and in the `EDEN_NX2_GPU_PROFILE` report: `fence kick (query report)`, `fence kick (setting)`, and `fence queue`. With both switches off, the kick keeps the old cause `fence wait`, so the profile's `Submits` lines do not change. Before, the kicks showed as `fence wait` and `InnerFence::Queue` showed as `-`. The other fence sites keep `fence wait`. With `EDEN_NX2_SUBMIT_SITES=1`, the render flush hook (GPURender serves the back's request) shows as `render flush hook`; with the switch off, its cause stays `-`.

Why the deferred kick is safe: the fencing thread asks the back for the submission when it waits for the fence (`InnerFence::Wait`, `Scheduler::WaitSubmitted`). The back serves the request between ring entries or before it sleeps. A forced wait (`WaitPendingFences`) still submits for itself, so the documented Ocarina of Time deadlock does not come back. This analysis is from the code. No run proves it.

#### Measurements pending

The console belongs to the owner, and no console session has run this change. Every acceptance criterion of issue #115 is open:

1. AC1: no 60 s `EDEN_NX2_GPU_PROFILE=1` capture in Hyrule Castle.
2. AC2: no table of submissions a second by Eden call site and the radv/ps5 `count`.
3. AC3: no answer whether one radv/ps5 submission equals one `Scheduler::Flush`.
4. AC4: no A/B of `EDEN_NX2_FENCE_FLUSH_US` at 500, 2000 and 0.
5. AC5: no measured 40% cut in castle submissions a second against fix57.
6. AC6: no `EDEN_CPU_FRAME frame_ms` comparison.
7. AC7: no 10-minute play in the forest and the castle.

The "Order to test" below is the plan for those runs. It holds no result.

#### Order to test

Rules for every run:

- Check the GPU accuracy setting first. With High accuracy, every fence takes the delayed path.
- Restart the game for each run. Load the same save.
- Use one fixed route in Hyrule Castle: the same path and the same camera, for 60 s. Before the route, stand for 30 s as a warm-up. Do not use the warm-up windows.
- Run each arm 3 times. Use the median of the 3 runs.
- Compare two values per frame: submissions per frame (`EDEN_SUBMIT_SITES per_frame`) and GPUBack ms per frame (`EDEN_CPU_FRAME gpuback`). Do not compare submissions per second: an arm with a lower frame rate shows fewer submissions a second.
- An arm wins only when both values are lower than the baseline by more than the spread of the baseline's 3 runs. Use at least 5% as the tolerance.
- Keep `EDEN_PROFILE=1` and `EDEN_CPU_FRAME=1` in the comparison runs. Do not set `EDEN_NX2_GPU_PROFILE` in timed runs.
- In every run, search the log for `Waited N s for the GPU thread to submit tick` (`Scheduler::WaitSubmitted`, `vk_scheduler.cpp`). One such line fails the arm: it is the hang signature of a deferred submission that nobody served.

Arms:

1. A (baseline): `EDEN_NX2_SUBMIT_SITES=1`. Read the sites. This run decides the next steps. The `fence kick (query report)` sites in A are the upper bound of what B can remove.
2. B: A plus `EDEN_NX2_FENCE_KICK_DEFER=1` plus `EDEN_NX2_PRESENT_FENCE_TRACE=1`. The trace shows if presents now wait longer for their fence. In B the kick shows as `kind=deferred cause=fence kick (...)`. The submission that serves it later shows as `cause=idle hook` or `cause=render flush hook`.
3. C: B plus `EDEN_NX2_FENCE_FLUSH_US=2000`. This is the only new value of the window. `500` is the default, so it repeats B. Also run B plus `EDEN_NX2_FENCE_FLUSH_US=0` as a control: `0` makes `DeferFlush` return false, so it cancels the deferral and `EDEN_NX2_FENCE_KICK_DEFER` has no effect.
4. D: A plus `EDEN_NX2_IDLE_FLUSH_US=500`, then `0`.
5. E: A plus `EDEN_NX2_FLUSH_DRAWS=256` (the default is 128).
6. F: A plus `EDEN_NX2_DMA_DEFER=1`.

Watch `frame_ms` and its peaks, not only the submission count. If most submissions come from the idle GPU, the draw budget, or `Finish`, B removes few of them.

Final runs:

1. Take the winner. Run it and the baseline 3 times each with every profile off: no `EDEN_PROFILE`, no `EDEN_CPU_FRAME`, no `EDEN_NX2_SUBMIT_SITES`. `EDEN_PROFILE=1` slows the castle from about 24 fps to 11-16 fps, so only this run gives the real gain. Compare the frame rate on the same route.
2. Play the winner for 10 minutes in the forest and 10 minutes in Hyrule Castle (issue #115, AC7). Look for new visual errors, the hang signature above, and freezes.

### Less host work per JIT entry

Each of the six guest cores enters the JIT 560-720 times per frame. Every entry paid host work that produced nothing. Three changes in `Eglantine/src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp` cut it. Two are switches in env.txt, both off by default. The first JIT made reads each switch once, and each JIT keeps the answer.

**`EDEN_JIT_NO_RUN_TIMER=1`**

- What it does: `MkwJitTimer` reads no clock and counts nothing.
- Why: the timer adds to `mkw_jit_ns` and `mkw_jit_calls`. They are private members of `Jit::Impl`, and no code in the repository reads them (searched: the whole tree, `headless/` and `tools/` included). A Run paid four clock reads and four locked adds for them. A dispatcher lookup paid two of each. The six cores' slots share cache lines, so the adds also moved those lines between cores.
- Default: off. Unset is the code as it was.
- Log: `EDEN_JIT_NO_RUN_TIMER=1` on stderr, once.
- Risk: none known. No consumer exists, so no other switch needs the timer. `EDEN_CPU_FRAME` does not use it: its hooks sit around `Jit::Run` in `arm_dynarmic_64.cpp` and are unchanged.

**`EDEN_JIT_REENTRY_CACHE=<n>`**

- What it does: each JIT keeps `n` entries of its own Run lookups. `1` is one entry: the last lookup. After an SVC the return stack misses, and Run took the group's spin lock, shared by the six cores, and did a hash find. A hit skips both.
- Values: 1 to 64, taken down to a power of two. A larger value is 64. Unset, 0, a negative number, or text is off.
- Why it is safe: an entry is `{location, code, epoch}`. The epoch is `JitGroup::forget_epoch`, new. `Invalidate`, `InvalidateLocation`, and `Clear` are the only calls that take a block out of the group (`blocks` is private), and each advances the epoch, under the group lock, before it takes any. `Register` only adds. An entry carries the epoch read before its lookup. A hit needs the same location and the same epoch, so a hit is the pointer a find made at that moment would return.
  - Cache clear and a full region: both go through `EdenClearGroup`, which calls `Clear`. The hit happens inside `EdenEnter`, whose test for a clear follows it as it follows a find.
  - Range invalidation and fastmem demotion: `Invalidate` and `InvalidateLocation`. Block unlink happens inside them, after the advance.
  - JitGroup changes: a JIT never changes its group, and the cache dies with its JIT. Joining and leaving do not touch the blocks.
  - `EDEN_JIT_PAGE_REUSE`: a compile-time pass. It takes no block out of the group.
  - The lazy code cache: it takes no memory back while a cache lives. A cache starts again only in `EdenClearGroup`.
- Default: off. Unset is the code as it was, with one exception: the three calls above each advance `forget_epoch` once, and nothing reads it then. Assumption, not measured: this cost is far below the cost of the invalidation itself.
- Log: `EDEN_JIT_REENTRY_CACHE=<entries>` once. Then each JIT prints `EDEN_JIT_REENTRY_CACHE core=N lookups=L hits=H` every 262144 lookups. The counts belong to a JIT: a second guest process prints its own lines with the same core numbers.
- Risk: a stale pointer would run wrong guest code with no sign. The argument above was made by reading. `tools/check-jit-reentry-cache.py` holds the sources to it and runs the two functions, as written, against a model. No build script runs that check yet. It was not run on the console. An invalidation anywhere empties every JIT's cache, so a title that invalidates code often gets few hits. One entry misses when the re-entry locations alternate. On a hit the development report's `lookups` and `hits` do not count that entry.

**No switch: a path counter slot for each core**

`eden_path` had four slots, so cores 3, 4, and 5 added to the same atomics. That is not false sharing and not a guest correctness issue: the adds are atomic. It is one cache line that three cores wrote on every Run. There are eight slots now. `eden_jit_path_counters` reports as before: cores 0-3 only, and core 3 is the sum of itself and every core above it.

**Review (2026-12-08)**

- The edited text compiled against stubs with the host compiler (Apple clang 21, `-Wall -Wextra -Wshadow -pedantic`): no diagnostics. The whole file was not compiled.
- With no switch, the stub gave the same clock reads, counts, and path counter report as the code before.
- A host stress ran `JitGroup` and the cache lookup, as written, on four threads against random invalidations and clears: 260 million lookups judged, 138 million hits, none stale. ThreadSanitizer reported no race. The same stress without the three epoch advances reported stale pointers. The stress is not in the repository.
- One fix: the value of `EDEN_JIT_REENTRY_CACHE` is read with `strtol`, not `atoi`.

**Not measured**

- The time saved per entry, and any change in frame time. Nothing was compiled as a whole or run on the console.
- The hit rate of the re-entry cache in Ocarina of Time. The stderr line gives it.
- How often the title invalidates code in play.
- Assumption: the gain is small. A clock read is about 26 ns, so four per Run at about 20,000 Runs a second is about 2 ms per second for each core, before the cost of the shared cache lines. This round does not address the memory pool.

**Order to test**

1. Host, before the console: run `eden-memory-check` with `EDEN_JIT_REENTRY_CACHE=16` in its environment (`tools/build-headless-host.sh` builds it). Its shared-JIT rounds run four cores against range invalidations, clears, and a precompiler, and check each core's result. Expect few hits there: each re-entry follows an invalidation.
2. Console, no switch. Check that the boot and the frame rate match the build before. This covers the path counter slots.
3. `EDEN_JIT_NO_RUN_TIMER=1` with `EDEN_CPU_FRAME=1`. Compare each core's `<jit>` and `<cpu>` per frame at equal `<runs>`.
4. Add `EDEN_JIT_REENTRY_CACHE=1`. Read `hits` over `lookups` for each core.
5. If the share of hits is low, try `EDEN_JIT_REENTRY_CACHE=16`, then `64`.
6. Keep a switch on only if a session shows no new crash or hang and the frame time does not get worse.

### Staging keep cap: an age rule

Evidence (console, cap 32): `EDEN_STAGING_KEEP cap=32MiB released=2 buffers 24576KiB this frame (1024 frames, 22618MiB so far)`. The count of frames with releases went from 512 to 1024 in about 21 s at 30 FPS. The cap freed 16-28 MiB at the end of nearly every frame, and the next frame made the same buffers again. The cap took the largest idle buffers and did not look at their last use.

- `EDEN_STAGING_KEEP_FRAMES=<n>` (default unset, off; 0 or a value that is not a number is off; 1 to 600; a larger value is 600, and so is a negative number). It acts only with `EDEN_STAGING_KEEP_MIB`. The cap lets go of an idle buffer only when n whole frames left it unused. A frame is one `StagingBufferPool::TickFrame` call of that pool; the renderer makes one call for each composite. A buffer used in the frame that ends counts 0 frames. With n=1 it stays at that frame's end and can go at the next one.
- Each pool entry carries the frame of its last use. The pool sets it when it makes a buffer, when it hands a kept buffer out again, and when a deferred buffer comes back (`FreeDeferred`). A deferred buffer counts from its return, not from its hand-out.
- A buffer the rule keeps still counts in the idle total. The cap then goes on to the older buffers, largest first. So the idle buffers can hold more than the cap: what the last n frames used stays.
- Unchanged: the sweep of buffers over 32 MiB, the sweep of a short pool, the level sweeps (one level a frame, each level every 64 frames), and the out-of-memory path. None of them looks at the age. An age over 64 therefore changes little for download and device-local buffers.
- With the switch unset, the cap's choices and its log line are the same as before. The pool still writes the last-use frame: one store for each buffer it hands out, 8 bytes more in each entry, and one counter step in each `TickFrame`.

Log. With the switch set, stderr names it once, at the first `TickFrame`: `EDEN_STAGING_KEEP_FRAMES=<n>`. If the cap is off the line ends with `(no effect: EDEN_STAGING_KEEP_MIB is off)`. The `EDEN_STAGING_KEEP` line then ends with ` age=<n>frames kept=<k> buffers <KiB>KiB (released in <r> frames, kept in <q>)`. `kept` is the idle buffers the cap passed over for their age this frame. With the age rule, the first count `(<N> frames, ...)` is the frames over the cap, also those that let nothing go. Use `released in <r> frames` and `<MiB> so far` to compare with the evidence above. The counters sum the two pools when the buffer arena is on, as before.

Choice of n. A buffer is idle only when the GPU is done with it. If the GPU is L frames behind, a buffer used in frame k is idle from the end of frame k+L, and its age is then L. The rule keeps it for its next use only when n is larger than L. L is not measured on the console.

Risk.

- The rule only holds back the cap. It never keeps a buffer that the pool without `EDEN_STAGING_KEEP_MIB` lets go. The idle memory can exceed the cap by every buffer of 32 MiB or less that the last n frames used. That amount is not measured.
- When the buffers of the last n frames alone reach the cap, every older idle buffer goes at each frame's end, where the cap alone stops at the cap. That includes the two idle uploads a level that the level sweep keeps. A buffer whose uses are more than n frames apart is then made again at each use. So a small n can make more buffers than the cap alone.
- The short-pool sweep and the out-of-memory path still free every idle buffer.

Not measured. The switch is not compiled for the console and not run there. No gain is measured. The checks ran on the host only, with Apple clang; CI compiles `tools/check-staging-keep.py` with g++ for the first time.

- `tools/check-staging-keep.py` models two 16 MiB uploads a frame with the GPU one frame behind. There n=1 does not keep two sets that take turns, and n=2 does. The cap alone made 66 buffers in 40 frames and n=2 made 12.
- A review run with random sizes, kinds and GPU delay (40 workloads of 400 frames, cap 32; not in the repository) made 3 to 9 % more buffers at n=1, 2 and 4 than the cap alone, and 54 % fewer at n=16. With the switch unset, the same run gave equal results for the code before and after the change, for 8 cap values.
- Neither model is the game.

Order to test, each with `EDEN_STAGING_KEEP_MIB=32`:

1. `EDEN_STAGING_KEEP_FRAMES=4`. Check that `released in <r> frames` and `<MiB> so far` stop growing in play, and read `kept=` for the memory the rule holds.
2. If the loss stops: `EDEN_STAGING_KEEP_FRAMES=2`, then `1`, to hold less. Keep the smallest value that stops the loss.
3. If the loss goes on at 4, or `<MiB> so far` grows faster than with the cap alone: `8`, then `16`.
4. At the chosen value, compare `EDEN_MEMORY` (largest free block) and the frame rate with the run without the switch.

### Placement of HostTiming, VSyncThread and the driver's kick thread

Nothing in this section is compiled for the console, run or measured yet. Both switches are off by default. Off leaves every thread where it was.

**`EDEN_PS5_PLACE=HostTiming=<cpus>/VSyncThread=<cpus>`** (default: not named; `PinWorker` in `headless/performance.cpp`). `EDEN_PS5_PLACE` is the existing switch. Until now it could not name these two threads. They are tracked workers: `RegisterWorker` returned before `PlaceSecondary`, and `PinWorker` returned for them. They kept the CPUs of the thread that started them. Now an entry for either name puts that thread on every CPU listed, as for a secondary thread. The thread prints `EDEN_WORKER_PLACED name=<name> mask=<hex> error=<errno> was=<hex>`. `was` is the set the thread had before. The app reads the entry each time the thread starts. The four guest cores and the GPU thread keep their rule: one CPU, the lowest one listed. Type digits only: the parser counts a CPU entry that does not start with a digit as CPU 0, for every name.

Risk: HostTiming runs the core's timed events, and VSyncThread signals each vsync. On a CPU that other threads keep busy they run late, and frame pacing and audio can stutter. On CPU 9 or 11 they take time from the core of the GPU thread or of the back. An `error` other than 0 means the kernel refused the set, and the thread stays.

**`EDEN_PS5_AV_SPLIT=0`** (default: on; `PlaceSecondary` in `headless/performance.cpp`, #116). In the one-cluster layout, the four audio threads (`DSP_AudioRenderer_Main`, `AudioRenderSystemManager`, `AudioManager`, `audio`) run on CPU 12 alone, and the movie decoder `nx2:vdec` runs on CPUs 1, 3, 5, 7, 9 and 11. libdav1d's worker threads inherit the decoder's set. Every other secondary thread stays on 9, 11 and 12. With the shared set, the six dav1d threads starved the audio renderer, and the music of Ocarina of Time's title screen stuttered (decode p99 38.9 ms). With the split, the owner heard clean music, and decode p99 fell to 12.4 ms (2026-12-13). `EDEN_PS5_AV_SPLIT=0` puts both back on the shared set. An `EDEN_PS5_PLACE` entry for one of these names still wins. Risk: a movie that plays during gameplay shares CPUs 1, 3, 5 and 7 with guest cores 4 and 5.

**`EDEN_PS5_PRIO_LADDER=1`** (default: off; `headless/thread_priority.h`, the console branch of `Common::SetCurrentThreadPriority`, #116). Before this switch, the console ran the generic branch: `SCHED_OTHER` with a POSIX-ordered number, which the console may ignore or read upside down. Threads of one priority are not time-sliced on the console, so a libdav1d worker or a shader compile can keep an audio thread off its CPU until it blocks. Every call now prints `EDEN_THREAD_PRIO name=<thread> level=<level> policy=<n> was=<n> now=<n> delta=<step|off> range=<min>..<max> error=<errno>`, once per thread and change. Off, the generic call runs as before, and the line shows what it did. On, the priority is the first priority the process read plus a step for the level: Low +40, Normal 0, High -20, VeryHigh -30, Critical -40. A lower number runs first. This order comes from Sony's libkernel (256 highest, 767 lowest, 700 default), from memory and not from a header in this repository. `EDEN_PS5_PRIO_LADDER=-1` mirrors the steps for a console that uses the POSIX order. The policy stays the thread's own, and the value is not clamped: a value that the kernel refuses gives `error` other than 0, and the thread keeps its priority. The movie decoder `nx2:vdec` gets the step +20 (between Normal and Low), before it opens libdav1d, so that the dav1d workers inherit it. `AudioManager` and the audio service thread `audio` now ask for High on the console, as the audio renderer's threads do. These two threads never set a priority before, so they call `Apply` with no fallback: off, they only print the line, and their priority does not change.

**`EDEN_PS5_PRIO=<name>=<step>/...`** (default: not set; `headless/thread_priority.h`, #116). The step for one thread name, with or without the ladder, for example `EDEN_PS5_PRIO=nx2:vdec=10/audio=-30`. Entries are separated by `/` or `;`, as in `EDEN_PS5_PLACE`. The step is a signed decimal number. An entry with another value is skipped. The switch is read on each call. A thread with no name (for example the PS5 AudioOut worker) cannot be named here.

**`EDEN_NX2_VDEC_AHEAD=<n>`** (default: 2; `DecodedAheadFrom` in `nx2_gsv.h`, #116). The decoded frames that `nx2:vdec` holds while no image is free, from 1 to 8. A frame is about 3 MB at 1080p. With libdav1d's own 3 frames in flight, 2 is about 83 ms of lookahead at 60 fps, and one 97 ms decode peak empties it. Each decode session prints `nx2:vdec decodes up to <n> frames ahead`. Risk: 6 adds about 12 MB and can change the pacing of a title that holds many images.

**`EDEN_NX2_VDEC_FRAME_DELAY=<n>`** (default: not set; `nx2_video_decoder.cpp`, #116). libdav1d's `max_frame_delay`, from 0 to 256, set with `av_opt_set_int` on the decoder's private data. Not set, dav1d picks: 3 frames in flight for 6 threads. The open prints `nx2 video: libdav1d max_frame_delay <n> (result <code>)`, or `default` when not set. A result other than 0 means FFmpeg refused the option. More frames in flight make a call block less often, and make the first picture come later.

#### Priority A/B plan (#116)

Use one build, the title screen, and 120 s for each phase. Keep `EDEN_PS5_ONE_CLUSTER=1` and the other lines of `env.txt`. Record the music, the first 10 s of the movie, `decode_us` p90, p99 and max, the count over 16.7 ms, the late drops, the ms behind at frames 600 and 4200, and the count of `trace output empty`.

The default layout is already the audio and decoder split (`EDEN_PS5_AV_SPLIT`): the audio threads on CPU 12, `nx2:vdec` on 1, 3, 5, 7, 9 and 11. This is the fallback layout of the Fable design, and its widened decoder set without CPU 12. The phases below add to it.

| Phase | `env.txt` lines | Pass condition |
|---|---|---|
| 0 | `EDEN_NX2_VDEC_TRACE=1` | `EDEN_THREAD_PRIO` lines show the policy, `was`, `range` and `error`; numbers match the last run |
| A | `EDEN_NX2_VDEC_TRACE=1`, `EDEN_PS5_PRIO_LADDER=1` | `now` differs from `was` and `error=0`; music clean; p99 under 16.7 ms; ms behind stays flat |
| C | A, plus `EDEN_NX2_VDEC_AHEAD=6` | Fewer drops in the first 10 s than A |
| D | C, plus `EDEN_NX2_VDEC_THREADS=4`, `EDEN_NX2_VDEC_FRAME_DELAY=2` | Equal to or better than C |

Phase 0 decides the rest. If `range` is 256..767 or `was` is near 700, use `EDEN_PS5_PRIO_LADDER=1`. If `range` starts at 0 and the default `was` is low, use `-1` (an assumption, not checked on the console). If phase A gives `error` other than 0, or `now` equal to `was`, the console does not take the change: keep the default layout and stop. To test whether priorities alone keep the music clean, run A again with `EDEN_PS5_AV_SPLIT=0`. Before a merge, compare the FPS in Kokiri Forest with phase A and phase 0: real priorities change every thread that asks for one, the guest cores and the GPU threads too.

Not measured:

- Whether libdav1d's workers inherit the priority of `nx2:vdec` on the console. If decode peaks stay in phase A, they do not.
- Whether the console orders priorities lower-first for the policy that the threads have.

**`EDEN_RADV_KICK_CPU=<cpu>`** (default: not set; `tools/patch-radv-kick-affinity.py`, `eden_radv_kick_place` in `headless/performance.cpp`). The driver makes `sceAgcSuspendPoint` on a thread of its own, the kick thread, after each submission. The driver starts that thread at the first submission, without a name, and detaches it. It never reaches `RegisterWorker`, so no switch of the app could place it. It keeps the CPUs of the thread that made the first submission. With the switch set, the kick thread reads it once as it starts, prints `radv/ps5: EDEN_RADV_KICK_CPU=<cpu>`, and calls the app. The app puts the thread on that one CPU and prints `EDEN_WORKER_PLACED name=RadvKick mask=<hex> error=<errno> was=<hex>`. The value holds for the whole process. A value that does not start with a digit counts as not set and prints nothing. The app refuses 64 and above and prints `mask=0 error=22`. The driver makes no affinity call of its own: the app's function is a weak name, as `eden_memory_recover` is.

Risk: the driver's source says that a late suspend point starts a submission up to a refresh late. A kick thread on a busy CPU can cost frames. This is a new driver patch, so the next CI build makes the driver again. If the log has `EDEN_ENV EDEN_RADV_KICK_CPU=...` and no `radv/ps5: EDEN_RADV_KICK_CPU` line once frames are shown, the value does not start with a digit or the build has a driver without the patch. The line `this link has no eden_radv_kick_place, not placed` means the app and the driver disagree: report it.

Not measured:

- The CPUs that HostTiming, VSyncThread and the kick thread have today. The `was` field of the first run answers this.
- Whether the 5.4 ms a frame inside `sceAgcSuspendPoint` is CPU time or waiting. If it is waiting, the kick thread's CPU matters little.
- Whether the console lets the app change the CPUs of a thread the driver started. The `error` field answers this.
- FPS and frame pacing with any layout below.

env.txt lines. The CPU numbers fit the layout in this file's log: guest cores on CPUs 0 to 7, the GPU thread on 8, the back on 10, the other threads on mask `1a00` (9, 11, 12). CPU 12 is the only one of those that is not an SMT sibling of the GPU thread or of the back. `EDEN_PS5_PLACE` is one variable: put all its entries on one line, separated by `/`. A second `EDEN_PS5_PLACE` line replaces the first.

| Layout | env.txt line |
| --- | --- |
| K12: kick thread on the shared CPU | `EDEN_RADV_KICK_CPU=12` |
| K11: kick thread on the back's sibling | `EDEN_RADV_KICK_CPU=11` |
| K9: kick thread on the GPU thread's sibling | `EDEN_RADV_KICK_CPU=9` |
| T12: both timing threads on CPU 12 | `EDEN_PS5_PLACE=HostTiming=12/VSyncThread=12` |
| T-shared: both on the set of the other threads | `EDEN_PS5_PLACE=HostTiming=9,11,12/VSyncThread=9,11,12` |
| T-split: one CPU each | `EDEN_PS5_PLACE=HostTiming=12/VSyncThread=11` |
| One thread only | `EDEN_PS5_PLACE=HostTiming=12` or `EDEN_PS5_PLACE=VSyncThread=12` |

Order to test. Use the same spot each time, and change one line per run.

1. No new line. Record FPS and the `EDEN_CPU_FRAME` numbers.
2. K12. Read `was` on the `name=RadvKick` line. `was=100` means the kick thread shared the GPU thread's one CPU. `was=400` means it shared the back's one CPU.
3. K11, then K9. Keep the best kick line, or none.
4. T12. Read `was` on the `name=HostTiming` and `name=VSyncThread` lines.
5. T-shared, then T-split.
6. If a T layout helps, test each name alone to find the thread that matters.

If the other threads' `EDEN_WORKER_PLACED` lines show mask `10aa` and not `1a00`, the title does not use the one-cluster layout. Then CPUs 9 and 11 are kept idle on purpose, and only the CPU 12 lines apply as written.

### Pipeline memory: kept limit, prebuild limit, failure memo

Three switches. `EDEN_PIPELINE_PREBUILD` and `EDEN_PIPELINE_FAIL_MEMO` are off by default; `EDEN_PIPELINE_KEEP` defaults to 5,000 since #144. None is measured on the console. Branch `perf3/pipelines`, head `4c7ce5cc`. Nothing was compiled: CI's PS5 build is the first compile of `vk_pipeline_cache.cpp` and `vk_graphics_pipeline.cpp`.

Evidence (build 48279184, Ocarina of Time). The boot load built 828 compute and 1,883 of 1,885 graphics pipelines. The background prebuild then built 4,243 more, and no draw had taken them. Host heap in use went from 294 to 1,618 MiB during that load, and driver memory rose 445 MiB. The kept limit was 55,978 (prebuild limit 54,093 plus 1,885 boot builds), so the console never evicted a pipeline. Two graphics pipelines failed at every try. The boot logged 10 such failures.

#### `EDEN_PIPELINE_KEEP=<n>`

- Default: 5000. Unset or a value that does not start with a digit gives 5000. `0` is off: the limit the memory gives. The most is 1,000,000.
- It replaces the kept limit that `KeptPipelines()` returns.
- The prebuild limit follows it: `n` minus the boot builds. Example: `3000` with 1,885 boot builds gives 1,115.
- `EvictUnusedPipelines` evicts when more than `n` pipelines are built in the cache. It takes the least recently used first. It takes only pipelines unused for 9,000 frames. It checks every 600 frames, and never before frame 9,000. At 30 FPS, 9,000 frames are 5 minutes. At a lower frame rate the wait is longer.
- The boot builds are not limited by `n`.
- Prebuilt pipelines that no draw has taken are outside the count. They are never evicted. The prebuild limit bounds them. The built total can reach about `n` plus the prebuild limit.
- With the switch on, a pipeline whose build failed is not evicted. Such a pipeline kept no SPIR-V, and a rebuild from its kept stages has no shaders.
- Risk: eviction has never run on the console. An evicted pipeline that is used again is built again. A place that needs many of them at once can stutter or freeze. Evicted pipelines are destroyed on the GPU thread.

#### `EDEN_PIPELINE_PREBUILD=<n>`

- Default: unset (off). `0` is a valid value. A value that does not start with a digit is off.
- It caps the cached pipelines that a boot load admits to the background prebuild. It only lowers the limit that the kept limit gives.
- With `0` no pipeline is admitted. At the evidence boot, 4,225 older-session pipelines and 18 other cached ones stay for their first draw.
- The pipelines that the last two sessions used still build at boot (`AwaitedUsedSessions`).
- With `0` the load no longer waits for older sessions' pipelines.
- Read from the code: a pipeline built at its first draw joins this session's used list, so the next two boots build it at boot.
- Risk: each pipeline left out is translated on the GPU thread and built at its first draw. The code comments say that building on first use stalled frames 4 times as often (title 1). They also say that Ocarina built pipelines for 1-2 s of every 10 s early in play when only two sessions were built ahead.

#### `EDEN_PIPELINE_FAIL_MEMO=1`

- Default: unset (off). Console build only.
- Cause: the build loop in `vk_graphics_pipeline.cpp` calls `RecoverForPipelineRetry` (`pipeline_build_failure.cpp`) after a failed `CreateGraphicsPipeline`. Each retry asks the guest memory service for 64 MiB. One build runs one try and four retries. The 10 boot failures are two pipelines with five tries each. The driver returns `VK_ERROR_OUT_OF_DEVICE_MEMORY` for a stage without a shader, short of memory or not. `vulkan_wrapper.cpp` and `eden_recovery.cpp` are not part of this path.
- With the switch on, a failure reads the pool's largest free block first.
  - 256 MiB or more: the build asks for no memory and runs once more. If that try fails with room too, the failure stands. The key is remembered (4,096 keys at most, for the life of the process). A remembered key's build fails before the driver is called.
  - Less than 256 MiB, or the block cannot be read: the build recovers and retries as before. The key is not remembered.
- When a key is remembered, one `LOG_ERROR` line names the drop decision: the create info's stage flags, whether its vertex stage held a shader module, and the driver's guard line (`vertex stage without a shader`, `binaries[MESA_SHADER_VERTEX]` is null). The line keeps the reason that the memo stops the repeats, so the drop is Eden's own decision and not the driver's (#16).
- Expected at the evidence boot, if the largest free block is 256 MiB or more at those builds: 4 failures in place of 10, and no recovery request for those two pipelines. The block size there is not measured.
- Limit: a pipeline that can never build and first fails while the pool is short still makes its 4 recovery requests.
- Risk: 256 MiB is a first guess. A failure from a resource other than pool memory that would clear within the 2.1 s of retry waits is no longer waited for. That pipeline then draws nothing for the rest of the process.
- The RADV patch is unchanged.

#### Log lines (tags, not switches)

- `EDEN_PIPELINE_KEEP=<n>: ...`, `EDEN_PIPELINE_PREBUILD=<n>: ...`, `EDEN_PIPELINE_FAIL_MEMO=1: ...`: one line when a switch is on, at its first read.
- `EDEN_PIPELINE_LIMITS kept=... boot_builds=... prebuild_limit=... older_sessions=... prebuild_admitted=... left_for_first_draw=...`: one line per boot load when KEEP or PREBUILD is on.
- `EDEN_PIPELINE_EVICT evicted=... built_before=... built_after=... kept=... kept_for_rebuild=... rebuilt_from_kept=... translated_again=...`: one line per eviction when KEEP or PREBUILD is on.
- `EDEN_PIPELINE_FAIL_MEMO pipeline=<hash> ...`: one line when a build gives up, when a remembered key is skipped, and when a failure found the pool short. At most 32 lines of each kind.
- `Graphics pipeline <hash>: Eden drops it for this session...`: one LOG line per key that `EDEN_PIPELINE_FAIL_MEMO` remembers. It names the stage flags, the vertex module and the driver's guard line, so the log keeps the reason for the drop.

#### What a rebuild costs (code comments, desktop figures)

- A built pipeline keeps its SPIR-V compressed with zstd, about a tenth of its size. Eviction moves it to `kept_stages` with the stage infos, about 25 KB per evicted pipeline.
- That store holds at most 1/64 of the reported RAM. The console's kept limit of 55,978 implies about 64 GiB reported, so the bound there is about 1 GiB. This is an inference from the boot log, not a reading.
- A rebuild from kept stages does not translate. It decompresses the SPIR-V and runs the driver build as a shader job.
- If the store dropped the entry, the pipeline is translated again on the GPU thread (about 8.5 ms) and built from the driver's pipeline cache (2-3 ms on NVIDIA, a full compile on some AMD drivers).
- The same comment reports 8,158 rebuilds in 80 minutes of Ocarina of Time, with multi-second freezes.
- The comments give no figure for RADV on the console.

#### Not measured

- The memory that each switch returns on the console, for the heap and for the driver. The 0.3 MiB per pipeline in `pipeline_eviction_policy.h` is an NVIDIA desktop figure.
- How much of the 1,324 MiB of heap and the 445 MiB of driver memory belongs to the 4,243 prebuilt pipelines.
- Whether RADV returns a pipeline's memory when the pipeline is destroyed. The driver's pipeline cache may keep the shaders.
- The cost of a first-draw build and of a rebuild after eviction on the console.
- The largest free block at the two failing builds. The log's `pool_free=9420MiB` is the sum of free pieces.
- Eviction together with the PS5-only draw paths. The holders of pipeline pointers were read, not tested.
- The boot load time with `EDEN_PIPELINE_PREBUILD=0`.

#### Checks

- `python3 -B tools/check-pipeline-fail-memo.py` compiles `pipeline_build_failure.cpp` for the console and for a host, and passes. It is not wired into `tools/build-headless-host.sh`.
- The new Catch2 cases in `Eglantine/src/tests/video_core/pipeline_eviction_policy.cpp` do not build. The same facts are `static_assert`s in `pipeline_eviction_policy.h`.

#### Order to test (one switch per session first)

1. `EDEN_PIPELINE_FAIL_MEMO=1`. Look for two `failed 2 times` lines and no `EDEN_CRAM_PACK recover asked=64MiB` after those failures. If `memory asked back as before` appears, the line gives the block size that was under 256 MiB.
2. `EDEN_PIPELINE_PREBUILD=0`. Compare heap and driver memory after the load with 1,618 MiB and +445 MiB. Compare the boot load with 50.4 s. Watch the first minutes of play and each new area for stutter. If the stutter is too much, try `1000`.
3. `EDEN_PIPELINE_KEEP=4000`. Play 10 minutes or more across areas. Read the `EDEN_PIPELINE_EVICT` lines: `rebuilt_from_kept` and `translated_again` count the rebuilds. Then try `3000`.
4. The three together.

## Post-process washout after the map (#117, 2026-12-13)

After the map, the scene stays washed out. Under memory pressure the collector drops the game's
960x540 RGBA16F and 640x360 D32F post-process targets with `gc-aggressive downloaded=false`
(GpuModified plus BadOverlap). The game then makes a new set of targets at another address. Their
first use takes the stale-page skip in `RefreshContents`, with no upload and no clear. They read
recycled host memory, Inf and NaN included, and an accumulation never recovers from those.

The fix gives such an image zeros through `DefineRecycledContents`, as the cache already does for a
pooled image. The stale-page skip stays, because it is OoT's frame rate (#818), and write-backs
stay off, because they regress Castle Town (#2038). The clear replaces a layout transition. It adds
no download, no staging buffer, and no CPU copy.

`EDEN_NX2_TC_STALE_ZERO`:

| Value | Effect |
|---|---|
| unset | On for OoT (0400486024DEC000) only |
| `0` | Off for every title: the image gets only its layout, as before |
| any other value | On for every title |

Console check: set `EDEN_NX2_TC_TRACE=1`. After the map, every `TCTRACE stale-skip` line of a
960x540 `fmt=16` or 640x360 `fmt=105` target must say `fill=zero`. With
`EDEN_NX2_TC_STALE_ZERO=0` the same lines say `fill=left`, and the washout must return. A line with
`pooled=1` came from the transient image pool, which gave zeros before this fix. The `fill=` and
`pooled=` fields come after `frame=`, so a parser that reads the line up to `frame=` reads it as
before. The 600-frame summary keeps its `pooled images given zeros` field for pooled images only,
and adds `zeroed stale-page skips` for images of their own that the switch gave zeros. The fps is not
measured yet. Run the Castle Town route against build #105; the drop must stay under 5%.

## Dark shadow square after the map closes (#120, 2026-12-14)

After the map closes, a dark square about 3 m around the player follows the character. The near
shadow cascade is GPU-written and BadOverlap. Ocarina of Time's collector write-backs are off
(#2038), so the collector dropped the image with `MarkStale` and no download. The next image over
the same guest range took the stale-page skip: with #117 it got zeros, so every depth sample was
zero and the square was in shadow. Without #117 it read recycled host memory.

The fix queues a collector write-back to guest memory for a GPU-written image the collector would
drop without one (downloadable, with a guest range). The image stays registered until the
write-back lands, as for any collector write-back, and goes after it. A write-back that cannot
land still marks the pages stale and removes the image. `EDEN_NX2_TC_GPU_DROP_WRITEBACK`:

| Value | Effect |
|---|---|
| unset or `0` | Off: the collector drops the image and marks its pages stale, as before |
| `1` | On: the collector writes the image back to guest memory before dropping it |

Console check: set `EDEN_NX2_TC_GPU_DROP_WRITEBACK=1`. Open and close the map in Castle Town
Market. The dark square around the player must not appear. With `EDEN_NX2_TC_GPU_DROP_WRITEBACK`
unset the square is expected as before. The host test `A dropped GPU-written image is written back
so its next image keeps the contents` drops and re-creates a GPU-written BadOverlap image.

A console run with `EDEN_NX2_TC_GPU_DROP_WRITEBACK=1` and `EDEN_NX2_TC_TRACE=1` showed the 4096x4096
D32_FLOAT and 12288x12288 D16_UNORM shadow depth maps dropped by `gc-aggressive` with
`downloaded=false`. Those images are not downloadable, so the write-back above does not cover them.
The next image over each range took the stale-page skip with `fill=zero` (#117). The owner decided
that the aggressive collector keeps a GPU-written depth image that has no guest copy instead of
dropping it. The accepted cost is about 350 MiB more device memory in the castle.

`EDEN_NX2_TC_KEEP_GPU_DEPTH`:

| Value | Effect |
|---|---|
| unset or `0` | Off: the aggressive pass drops the image and marks its pages stale, as before |
| `1` | On: every pass skips a GPU-written depth image with no guest copy, but only the newest such image at an overlapping range (#197) |

The switch is off by default until a console test shows no slowdown. The other collector passes
(normal, high priority and bad overlap) keep their behaviour. The trace keeps its `delete` lines,
and a skipped image logs one `TCTRACE keep-gpu-depth gpu=... fmt=... WxHxD guest=...KiB frame=...`
line with its address and size. The host test `The aggressive collector keeps a GPU-written depth
image behind its switch` runs an aggressive pass over a GPU-written depth image and a GPU-written
colour image: with the switch on the depth image stays and the colour image goes; with the switch
off the depth image is dropped and the next image over the range gets zeros from the stale-page
skip.

Console check: set `EDEN_NX2_TC_KEEP_GPU_DEPTH=1` and `EDEN_NX2_TC_TRACE=1`. Open and close the map
in Castle Town Market five times. The shadows must stay correct, and the trace must show no
`gc-aggressive` delete for gpu `0x8172fd0000` or `0x8180fa0000`. Compare with
`EDEN_NX2_TC_KEEP_GPU_DEPTH=0` for the frame rate.

On 2026-12-19 a trace showed that keeping every such image also kept the old sizes of a depth map
that Ocarina of Time resizes at one GPU address across frames (#197). The fix keeps only the
newest GPU-written depth image at an overlapping range; an older image is collected as before.
The section for #197 below has the evidence.

## GPU drain and per-draw state statistics and skips (#179)

Three switches, all off by default. EglantinePS5 reads each one once at start, in
`VideoCore::CreateGPU`. No existing log field changed.

**`EDEN_PS5_DRAIN_STATS=1`** (`nx2_drain_stats.h`, `gpu_split.cpp`, `vk_rasterizer.cpp`,
`vk_graphics_pipeline.cpp`): logs one `GpuSplit drains in <s> s by site:` line per second. The line
gives each `DrainSite`'s count and total wait time in ms, and the call, skip count and average work
time of `UpdateViewportsState` and `GraphicsPipeline::ConfigureImpl`. Off, the counters and timers
do nothing.

**`EDEN_PS5_SAME_VIEWPORTS=1`** (`nx2_same_state.h`, `UpdateViewportsState`): skips the viewport
rebuild when the viewport registers, device limits, resolution scale, jitter, recording epoch and
render pass serial match the previous recorded draw on the same scheduler. The skip still marks
scissors dirty.

**`EDEN_PS5_SAME_CONFIGURE=1`** (`nx2_same_state.h`, `GraphicsPipeline::ConfigureImpl`): skips the
full configure when every state input matches the previous recorded draw in the same recorded
command buffer epoch and render pass. The gate checks bindings, descriptor payload, descriptor
buffer generation, separate set, texture and sampler tables, render target serials, buffer cache
serials, geometry and vertex stream registers, and delta and computed-handle validity.

Not measured on the console. Off, behaviour is unchanged. The host tests in
`Eglantine/src/tests/video_core/ps5_drain_state.cpp` cover the switches, the window format, the
cost timer, and every field of both gates.

## Open

- ~640 MiB of VMA allocations not counted by either cache, and ~460 MiB of block slack in 16 MiB
  blocks. Per-allocation tagging would say which (image alignment/padding, descriptor buffers,
  scratch and stream buffers are the candidates).
- JIT: per-core caches for Switch 2 hold ~450 MiB; capping them costs recompiles.
- Guest code speed for the 33 ms frame: see "Guest code speed (2026-12-08)" and "JIT speed
  switches (2026-12-08, round 2)". `EDEN_JIT_OPT` is not measured; `EDEN_CPU_FRAME=1` must name
  the limiting thread first.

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

## Fault handler's wait for a block (issue #197, 2026-12-18)

The installed build `b70765fa10` ended with SIGSEGV code 2 at `0x81b0e00000` (the start of guest
slot `0xD87`) on `CPUCore_1`, with the rip in generated code. The largest free block was 1 MiB of
12224 MiB, pool free was 1-14 MiB for minutes, and the worst frame was 3072 ms.

A written slot's fault handler (`HandleGuestWriteFault`) locks the slot and calls `WaitForBlock`.
`WaitForBlock` calls `RecoverMemory(2 * SparseSlot, false, false, 0, 0)` every 20 ms for up to
2 s. That call has `driver=false, wait=false`, so the own-slot last resort gated on `driver && wait`
(`EDEN_SWAP_LAST_RESORT_OWN_S`) never ran for it. When no Idle slot was older than
`EDEN_CRAM_URGENT_IDLE_S` (2 s), the wait failed, the handler recorded `Refused(address, 2, state)`
and returned false, and the SIGSEGV handler wrote the crash report: about 2 s of the 3072 ms frame
plus the refusal.

Two switches, both off by default, both read once:

- `EDEN_SWAP_FAULT_LAST_RESORT_OWN_S=<s>`: the fault handler's wait uses the same Own-slot and
  Clean-slot reclaim as a waiting request, with `<s>` as its cold limit. The gate is the pure
  `Eden::GuestMemory::FaultReclaim::OwnColdSeconds` (`src/fault_reclaim.h`). Suggested first value:
  30. The same risk as `EDEN_SWAP_LAST_RESORT_OWN_S` applies: unwritten is not unread.
- `EDEN_CRASH_GUEST_REFUSAL=1`: the crash report adds a `guest write refused:` line naming the
  address, why and slot state from `eden_guest_write_refused`, so a refusal is told apart from a
  real guest fault.

Not measured on the console yet. `tools/check-fault-reclaim.py` and
`tools/check-crash-report.py` cover the gate and the report line.

## Renderer thread write fault in the same wait (issue #197, 2026-12-19)

The build `d227424258` ended with SIGSEGV code 2 at `0x83709f5040`, inside guest slot `0x1B84`
(offset `0x1F5040`), on the `GPUBack` thread. The address is in the guest sparse range
`0x8000000000`, and the trap error `0x7` speaks for a write to a present read-only page. The
stack scan of the crash report points at `BufferCache::WriteReadDownloads` and
`Tegra::MemoryManager::GetSubmappedRangeImpl` (`llvm-nm -n` on the build symbols; the DWARF
line table did not match the offsets). The largest free block was 1 MiB of 12224 MiB, the swap
store held 2378 MiB of 16384, and the frame rate was 1.696 FPS worst 4066 ms.

The path is the same as the 2026-12-18 crash. A GPU readback copies its result into guest memory
from a host thread. When the destination slot is Zero, Shared, Packed or Clean, the write faults
on the read-only mapping and `ServiceSignal` calls `HandleGuestWriteFault` on the `GPUBack`
thread. The handler promotes the slot and calls `WaitForBlock`. With no block left, the same
`driver=false, wait=false` call skipped the own-slot last resort and refused the write, so the
signal handler returned false and the process died. The `GPUBack` thread is not a guest core, so
the refusal looks like a host crash in the renderer. `EDEN_SWAP_FAULT_LAST_RESORT_OWN_S=30` and
`EDEN_CRASH_GUEST_REFUSAL=1` apply to this path without a code change: the switch gates
`RecoverMemory` for every thread that reaches `HandleGuestWriteFault`.

## Kept GPU depth images grew the driver memory (issue #197, 2026-12-19)

The landed fix `1de5d424a3` (the fault handler's own-slot last resort) did not stop the issue #197
crash on the console. The build from artifact `build_638` ended with SIGSEGV code 2 at
`0x8193000000` (slot `0xC98`), on `CPUCore_5`, 217 s after app start. The largest free block was
1 MiB of 12224 MiB, the heap held 2080 MiB, the swap store held 3379 MiB written 209 MiB, and the
log had 31 `EDEN_CRAM_PACK last_resort_own` lines and no `guest write refused` line. A second run
with `EDEN_SWAP_FAULT_LAST_RESORT_OWN_S=30` and `EDEN_CRASH_GUEST_REFUSAL=1` did not crash, but it
stalled: driver 5949 MiB, guest held 1386 MiB, frame rate 0.076 FPS worst 21327 ms, heap holds
2342 MiB, pool largest free block 14 MiB. With `EDEN_NX2_TC_KEEP_GPU_DEPTH=0` on the same long
map-cycle replay, driver memory stayed at 2.7-3.2 GiB, guest held 2.8-4.0 GiB, the frame rate stayed
at 24-38 FPS, and the log had no last-resort line through frame 10590.

A trace with `EDEN_NX2_TC_TRACE=1` and `EDEN_LOG_FILTER=*:Error HW.GPU:Warning` found the growth.
In 3 map cycles the log had 566406 `keep-gpu-depth` lines and 356 unique GPU/fmt/size tuples.
Ocarina of Time resized one depth map at GPU address `0x814f60d000` across frames 5442-5922
(1130x1130 to 1179x1179, about 5 MiB each). Each new size is a separate overlapping image with no
guest copy, and the switch kept every old size forever. The four large kept maps were also there:
`0x8180fa0000` 12288x12288 D16 (288 MiB), `0x8172fd0000` 4096x4096 D32 (64 MiB),
`0x8192fa0000` 4096x4096 D16 (32 MiB), and `0x81272e2000` 4096x4096 D16 (32 MiB).

The fix adds the pure `VideoCommon::WritebackSwitches::KeepGpuDepthImage` and makes `KeepsGpuDepth`
drop an image when `overlapping_images` holds a newer GPU-written depth image with no guest copy
(newer `creation_frame`, then image id). The newest image at the range stays, so the two shadow
maps of #120 stay. Tests: `A GPU depth image that a newer depth image overlaps is not kept` and
`An older GPU depth image overlapped by a newer one is not kept`.

## Large ASTC staging and software blit buffers (issue #173, 2026-12-19)

The reopened #173 crash (`crash-20261219-222609`) ended with `std::bad_alloc` on `GPUBack` inside
`SoftwareBlitEngine::Blit` for a 16 MiB buffer while the largest free block was 2 MiB, after
several 88 MiB staging allocations failed. Two causes are behind it.

The 88 MiB requests are ASTC arrays that the runtime transcodes to BC (`WillUseGpuBcnTranscode`).
On a base PS5 `UseBc3ForSwitch2OnSmallCards` turns on BC3 recompression, so
`AstcDecodesByLayer` is false and the `EDEN_ASTC_LAYER_UPLOAD_MIB` layer path does not run; the
whole image goes through `UploadStagingBuffer(MapSizeBytes)`. Two switches, both read once:

- `EDEN_ASTC_BC_LAYER_UPLOAD` (unset: on for a Switch 2 title, as the layer upload default of
  #173 item 1, and off for other titles; `0` off, `1` on): a BC-transcoded ASTC array takes the
  layer path too (`AccelerateImageUploadLayers` calls `TranscodeAstcToBcn` for the group of
  layers in the staging buffer). The group layer count uses the larger of the ASTC layer bytes
  and the BC output layer bytes (`AstcBcLayerOutputBytes`), so the input group and the BC output
  or decode scratch request both fit the pool's largest free block when it is known. It still
  needs `EDEN_ASTC_LAYER_UPLOAD_MIB` (or the Switch 2 default of 8 MiB) to be on. Cost:
  `TranscodeAstcToBcn` runs per group of layers; each group records its own decode and copy work,
  and the decode image reuse is shared across groups.
- `EDEN_SW_BLIT_LIMIT_MIB=<MiB>` (default 0, off; 1 to 32): `SoftwareBlitEngine::Blit` computes its source,
  destination and intermediate scratch buffer sizes (`SoftwareBlitBufferBytes`). When the largest
  is over the limit, Blit logs once and returns false without allocating; inside the limit, a
  failed allocation is caught and returns false instead of ending the session. When the switch is
  off the old allocations and behavior are unchanged. A skipped blit leaves the destination
  unchanged, so expect missing or stale copies on the console when the limit is low.
