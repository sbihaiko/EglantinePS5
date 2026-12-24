// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

// SPEC 29 follow-up: Lichii's Phase 9 to 14 port (zortos293/Lichii nx2 26c26cb49b, 86d2f62624,
// c96f32983a, and the Phase 12 to 14 commits). Each phase is one logical patch group and carries
// one switch, off by default, so a regression names its phase and turns it off from env.txt:
// - EDEN_NX2_PORT_PHASE9=1: in-place unlent ring emplacement, constant-buffer page cache, clean
//   invalidation cache, GPU-written generation, upload and indirect-reset fast paths.
// - EDEN_NX2_PORT_PHASE10=1: GPUBack hot path, zero-init emplacement, owed-word filter, read
//   download fence skip, and the wider clean invalidation cache.
// - EDEN_NX2_PORT_PHASE11=1: unlent FlushRegionForRead and early downloads, dynamic-aware
//   pipeline key mask, tracked engine writes, and the dirty vertex-buffer scan.
// - EDEN_NX2_PORT_PHASE12=1: deferred render flush, the render image cache, the constant-buffer
//   and uniform binding skips, the queued early host read, and the host descriptor page cache.
// - EDEN_NX2_PORT_PHASE13=1: the write-combined uniform stream path, local write dedup, and the
//   buffer LRU tick.
// - EDEN_NX2_PORT_PHASE14=1: the deeper follower ring and the 16-page clean-invalidation
//   generation cache.
// SPEC 29 follow-up, #46: the seven perf commits Lichii landed after Phase 14. Each keeps its own
// switch, off by default. This commit (SPEC 29, #54) consumes only EDEN_NX2_PORT_FRAMEPACING. #94
// removed the back-loop switch because no code read it; #58 restores it, and GpuSplit's back loop
// and the rasterizer read it once at start. The other five are declared here because f72f96acc3
// declares them, and their consuming commits follow in chain B.
// - EDEN_NX2_PORT_FRAMEPACING=1: Mario Kart World runs a frame ahead, GPURender composites unlent,
//   the back-side frame tick splits into a light and a full half, and the front sleeps 150 us.
// - EDEN_NX2_PORT_PERF_COMMON=1: the common, core and Dynarmic half of the #3166 port.
// - EDEN_NX2_PORT_PERF_GPU=1: the video_core half of the #3166 port (GpuSplit sync, DmaPusher,
//   Turing macro JIT, AddInstances).
// - EDEN_NX2_PORT_PERF_CACHES=1: the buffer, texture, query and sampler fast paths of #3166.
// - EDEN_NX2_PORT_PAGE_TLB=1: the 128-entry big-page TLB, the cached fast-draw mask and the
//   aligned delta.
// - EDEN_NX2_PORT_MEM_FAST=1: MemoryManager cache-line split, the 4 KiB small-page TLB, the
//   inline SSE2 uniform copies and compare, the inline state block copy, the front-hold skip and
//   the direct register zeroing in the Turing macro JIT.
// - EDEN_NX2_PORT_BACKLOOP=1: the inlined GpuSplit back-loop fast kinds (wrap, engine and state
//   run in the loop instead of Execute) and the 128-entry clean-invalidation table.
// SPEC 29 follow-up, #79: the hinted cube array Maxwell GOB order (zortos293/Lichii nx2
// e0d3963449). Off by default, so only the BC7 rule of the base sets the layout.
// - EDEN_NX2_PORT_CUBE_GOB=1: a block-linear cube array whose descriptor carries the load/store
//   hint keeps the Maxwell GOB order.
// #84: the native GPU layout override (zortos293/Lichii nx2 70b294b3e4 and the DMA half of
// b0f1f6eb27):
// - EDEN_NX2_PORT_NATIVE_LAYOUT=1: the TotK and BotW Switch 2 Editions read every hinted
//   block-linear upload in the Maxwell GOB order, the cache tracks native-order pages and
//   GPU-written images, and software block-linear DMA follows that order. Off by default: with
//   the switch unset the cache and the DMA keep the base order.
// #78: the trap, deadlock and payload race fixes (Lichii nx2 c8aa9e0a82, 3c46311fd0, 6fd277e6b3).
// Each part keeps its own switch, off by default, so a regression names it and turns it off:
// - EDEN_NX2_READ_TRAP_RETENTION=1: unmapping a guest region forgets that region's armed read
//   traps, a rasterizer recache or a map over the region keeps them, and the Memory seam reports
//   them. Off, a map and an unmap leave the traps alone and the seam reports false, as before.
// - EDEN_NX2_RENDER_LOCK_PARK_VERIFY=1: a back join for GPURender reports when it holds a watched
//   cache lock. Off, the join takes no extra lock check, as before.
// - EDEN_NX2_RENDER_PAYLOAD_GUARD=1: a back-thread guest read waits for a posted payload write
//   that covers the same page. Off, the back posts no payload write and reads wait for nothing.
// - EDEN_NX2_RENDER_LOCK_ORDER=1: the payload guard never joins GPURender while the back holds a
//   watched cache lock, which GPURender's FenceManager::SignalOrdering takes. Off, the guard
//   joins whatever lock the back holds.
// - EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES=1: an unlent clear leaves the viewport swizzle flag on
//   the back's engine for the next draw. The follower path now keeps it in every case (#199);
//   this switch stays parsed for config compatibility.
// SPEC 29, #36: the render thread default and its dedicated core (zortos293/Lichii nx2
// b04bdf269e):
// - EDEN_NX2_PORT_RENDER_THREAD=0: a kill switch. The render thread is off, whatever render_thread
//   says. Unset or 1, the render_thread setting decides, and it defaults to on.
//   EDEN_NX2_RENDER_FOLLOWER still overrides it either way.
// - EDEN_NX2_PORT_RENDER_CORE=1: on a CPU with 8 or more performance cores, GPURender gets a
//   physical core of its own, and the guest cores keep off it. Off by default.
// SPEC 29, #37: the back's idle hook wake (Lichii PR 3197, 12d3d766b5):
// - EDEN_NX2_PORT_BACK_QUIET=1: a request for the back's idle hook also wakes the back while
//   GPURender flushes, and the back runs the hook and marks back_quiet at once. Off, the request
//   is RequestIdleHook, as before.
// - EDEN_NX2_PORT_BACK_FRAME_BOUNDARY=1: the OoT camera area and actor capture reset on GPUBack at
//   the back's frame boundary and at each composite, not on GPURender's tick. Off, the reset
//   stays on GPURender's tick, as before.
// - EDEN_NX2_PORT_PAYLOAD_SYNC_SKIP=1: a payload sync with no GPU buffer behind any of its
//   addresses skips the staging upload, the barriers and the copies. Off, it runs them all, as
//   before.
// SPEC 29, #123: the GPU-written bitmap hunk of Lichii 53e049bf50 (zortos293/Lichii nx2):
// - EDEN_NX2_PORT_WRITTEN_WORDS=1: Nx2MayBeGpuWritten tests the bitmap a word at a time. Off, it
//   tests one page at a time, as before.
// - EDEN_NX2_PORT_BACK_RELOAD=1: a back that caught up with the published position reloads it
//   after an entry. A position that grew keeps the batch going through the new entries; one that
//   stayed ends the batch, where the path after the loop hands the ring space back. Off, the back
//   ends the batch at the position it loaded before the loop.
// - EDEN_NX2_PORT_SETTLED_RAN=1: a write the back already ran is settled, even while an older
//   fenced release waits. Off, a queued write below the target counts as unsettled, as before.
// SPEC 29, #124: the 2D blit destination of Lichii 05c43ff125 (zortos293/Lichii nx2, PR 3231):
// - EDEN_NX2_PORT_FERMI2D_DST=1: a 2D blit's destination is a cache write, sized from the
//   shadowed dst registers, so an acquire need not drain the back. Off, a blit writes unplaced,
//   as before.
// - EDEN_NX2_PORT_PACK_ONE_WORD=1: Writes::PackInto packs a single dirty register word in one
//   pass. Off, it counts the word first, as before.
// - EDEN_NX2_PORT_DIRECT_ENTRIES=1: a graphics draw with at most 24 buffer descriptors collects
//   its update entries straight into the back half. Off, the queue collects them and the entries
//   are copied, as before.
// SPEC 29, #125: the video_core half of Lichii 0f13dd08c9 (zortos293/Lichii nx2, PR 3206):
// - EDEN_NX2_PORT_SEMAPHORE_PAGE=1: an acquire on a queue semaphore first page waits only for the
//   other writes to that page, not for shader stores. Off, shader stores count there as well.
// - EDEN_NX2_PORT_ACQUIRE_CACHE_ONLY=1: an acquire that only shader stores hold back waits
//   without a drain when the word it reads does not match the value the queued write leaves.
//   Off, that acquire drains, as before.
// SPEC 29, #155: the front constant-buffer bind of Lichii 0f13dd08c9 (zortos293/Lichii nx2, PR 3206):
// - EDEN_NX2_PORT_CB_BIND=1: a bind_groups[stage].raw_config write the front can settle goes to the
//   back as one CbBind entry, and a re-bind that repeats the bound buffer is elided. Off, every such
//   write is sent as a state write, as before.
// SPEC 29, #126: the GPUBack half of Lichii 6e429eb4c3 (zortos293/Lichii nx2, PR 3217):
// - EDEN_NX2_PORT_OWED_FLAT=1: with EDEN_NX2_PORT_PHASE10=1, the owed-word flat set holds 32
//   words, and an overlap check that the flat set settles returns without a map walk. Without
//   PHASE10, or with OWED_FLAT off, the flat set holds 8, as before.
// - EDEN_NX2_PORT_STREAM_FAST=1: a stream request that fits the current region, which the ring
//   already checked this lap, takes the fast path with no tick query. Off, every request runs the
//   full region check, as before.
// - EDEN_NX2_PORT_HANDLE_CACHE=1: the back's texture handle programs read their words through the
//   page-cached read and resolve each storage buffer base once per call. Off, they read guest
//   memory word by word, as before.
// SPEC 29, #38: the MemoryManager hunk of Lichii cc549b0d15 (zortos293/Lichii nx2, PR 3246):
// - EDEN_NX2_PORT_SPAN_READ=1: ReadBlockUnsafe copies multi-page ranges through GpuToCpuSpan and
//   the page TLB, and falls back to ReadBlockImpl only for unmapped, sparse or non-continuous big
//   pages. Off, any read outside one 4 KiB page takes ReadBlockImpl, as before.
// - EDEN_NX2_PORT_FLUSH_GUARD=1: the unlent draw calls FlushCaching only when the memory manager
//   holds cached writes or deferred CPU writes. Off, every unlent draw calls FlushCaching, as
//   before.
// SPEC 29, #39: the vertex dirty flags across an unlent clear (zortos293/Lichii nx2 1fcb83b331,
// PR 3266):
// - EDEN_NX2_PORT_VERTEX_DIRTY_KEEP=1: an unlent clear leaves VertexBuffers and VertexInput on the
//   back's engine for the next draw's pipeline lookup and BufferCache::UpdateVertexBuffers. The
//   follower path now keeps both in every case (#199); this switch stays parsed for config
//   compatibility.
// SPEC 29, #136: the cold-cache freeze parts of conongnang/Lichii 0a108b0b5a:
// - EDEN_NX2_PORT_DEPTH_ONLY_HISTORY=1: a native draw that writes no color (a shadow map) skips
//   with the pending pipeline when its depth target was first written in an earlier frame. Off, it
//   waits for the build, as before.
// - EDEN_NX2_PORT_PACED_IMAGE_DESTROY=1: a frame destroys an eighth of the sentenced image backlog,
//   at least 256 MiB, and all of it under memory pressure. Off, every free sentenced image is
//   destroyed in the frame, as before.
// SPEC 29, #134: the written native bindings of danueecitizen's patch 0338:
// - EDEN_NX2_SSBO_WRITES_SIZED=1: a written native compute binding takes the size its pointer's
//   word states, so fewer bytes count as GPU-written. DLSS passes keep their full range. Off, the
//   bare range, as before.
// SPEC 29, #133: the read download wait of GPURender (Lichii PR 3330, 224d7c0558):
// - EDEN_NX2_PORT_PLAYS_READ_DOWNLOADS=0: a kill switch. GPURender waits for a read download it
//   plays itself, and an unlent read plays its download after its query flush, as before. Unset or
//   1, GPURender skips such a download and an unlent read plays its download first.
namespace VideoCore::PortSwitches {

inline std::atomic<bool> g_phase9{false};
inline std::atomic<bool> g_phase10{false};
inline std::atomic<bool> g_phase11{false};
inline std::atomic<bool> g_phase12{false};
inline std::atomic<bool> g_phase13{false};
inline std::atomic<bool> g_phase14{false};
inline std::atomic<bool> g_frame_pacing{false};
inline std::atomic<bool> g_perf_gpu{false};
inline std::atomic<bool> g_perf_caches{false};
inline std::atomic<bool> g_backloop{false};
inline std::atomic<bool> g_page_tlb{false};
inline std::atomic<bool> g_mem_fast{false};
inline std::atomic<bool> g_cube_gob{false};
inline std::atomic<bool> g_native_layout{false};
inline std::atomic<bool> g_read_trap_retention{false};
inline std::atomic<bool> g_render_lock_park_verify{false};
inline std::atomic<bool> g_unlent_clear_keep_swizzles{false};
inline std::atomic<bool> g_render_payload_guard{false};
inline std::atomic<bool> g_render_lock_order{false};
inline std::atomic<bool> g_render_thread_off{false};
inline std::atomic<bool> g_render_core{false};
inline std::atomic<bool> g_back_quiet{false};
inline std::atomic<bool> g_back_frame_boundary{false};
inline std::atomic<bool> g_payload_sync_skip{false};
inline std::atomic<bool> g_written_words{false};
inline std::atomic<bool> g_settled_ran{false};
inline std::atomic<bool> g_back_reload{false};
inline std::atomic<bool> g_fermi2d_dst{false};
inline std::atomic<bool> g_pack_one_word{false};
inline std::atomic<bool> g_direct_entries{false};
inline std::atomic<bool> g_semaphore_page{false};
inline std::atomic<bool> g_acquire_cache_only{false};
inline std::atomic<bool> g_cb_bind{false};
inline std::atomic<bool> g_owed_flat{false};
inline std::atomic<bool> g_stream_fast{false};
inline std::atomic<bool> g_handle_cache{false};
inline std::atomic<bool> g_span_read{false};
inline std::atomic<bool> g_flush_guard{false};
// SPEC 29, #38: the rest of the MemoryManager hunk of Lichii cc549b0d15 (zortos293/Lichii nx2,
// PR 3246):
// - EDEN_NX2_PORT_MEM_TLB_LARGE=1: the page TLB grows to 512 big-page and 1024 small-page entries
//   with Fibonacci hashing, and a one-entry last-translation cache serves repeated translations.
//   Off, the TLB keeps its 128 and 256 entries and walks the table on every translation, as
//   before.
// - EDEN_NX2_PORT_ARENA_TICK64=1: with EDEN_NX2_PORT_ARENA_FAST=1, the buffer arena's fast clock
//   cache holds its mapped cursor and known GPU tick for 64 stamps instead of 16, and
//   BufferArena::GpuTickFast returns the cached GPU completed tick. Off, the cache keeps the
//   16-stamp window of PR 3217, as before.
// - EDEN_NX2_PORT_STAGES_CLEAN=1: ShaderCache::StagesClean reports whether the last valid
//   RefreshStages still describes the shader stages, and
//   PipelineCache::CurrentGraphicsPipeline keeps its current pipeline without refreshing the
//   stages when the stages are clean, the key unchanged, no vertex input lent and the draw not a
//   native mesh draw. Off, the lookup refreshes the stages and the key as before.
// - EDEN_NX2_PORT_STAGING_UNSHARED=1: StagingBufferPool's unshared flag disables the shared
//   stream pool, so a pool owned by one thread keeps its stream buffer to itself. Off, the flag
//   changes nothing and the base shared-pool rule answers, as before.
// - EDEN_NX2_PORT_NOTE_POOLS_FAST=1: GpuSplit::NotePools remembers the last TIC and TSC pool
//   ranges and their slots, and a draw that notes the same ranges bumps those slots' packet
//   without walking the pool ranges. Off, every note walks the pool ranges, as before.
// - EDEN_NX2_PORT_SSBO_SINGLE_RANGE=1: a storage binding clamped by a native or table pointer
//   whose aligned start stays in the pointer's 4 KiB page is known single-range, and
//   ResolveMultiRangeStorage returns without querying the virtual ranges. Off, every binding
//   queries the virtual ranges, as before.
// - EDEN_NX2_PORT_INLINE_UPLOAD_SKIP=1: InlineMemoryFromGuest skips its second upload when
//   SynchronizeBuffer already uploaded the bytes, the range stays in one page and no GPU-modified
//   range covers it. Off, every inline upload uploads the bytes, as before.
// - EDEN_NX2_PORT_WHOLE_USAGE=1: a Vulkan buffer not uploaded for more than 64 stamps is tracked
//   as a whole buffer, and a range repeating one of the two last tracked ranges is not tracked
//   again. Off, every use tracks its range in the fine tracker, as before.
inline std::atomic<bool> g_mem_tlb_large{false};
inline std::atomic<bool> g_arena_tick64{false};
inline std::atomic<bool> g_stages_clean{false};
inline std::atomic<bool> g_staging_unshared{false};
inline std::atomic<bool> g_note_pools_fast{false};
inline std::atomic<bool> g_ssbo_single_range{false};
inline std::atomic<bool> g_inline_upload_skip{false};
inline std::atomic<bool> g_whole_usage{false};
// SPEC 29, #38: the render deferral and push fast paths of Lichii cc549b0d15 (zortos293/Lichii
// nx2, PR 3246) with the fog and read-race repair of bfa3287233 (PR 3259). Each part keeps its
// own switch, off by default, so a regression names it and turns it off:
// - EDEN_NX2_PORT_DEFERRED_RENDER=1: GPUBack defers clean small uniform buffers (up to 16 KiB)
//   and graphics handle constant-buffer slices to GPURender through a lock-free render uniform
//   pool and a 16 MiB inline snapshot ring, and GPURender resolves them directly into descriptor
//   entries. Every deferred uniform and handle slice is snapshotted into the ring on GPUBack, so
//   GPURender never races with guest CPU writes. Off, GPUBack binds uniforms and resolves handles
//   synchronously, as before.
// - EDEN_NX2_PORT_DEFERRED_RENDER=1 also replaces the native-bank frame memo with a content hash
//   checked on every bind (the PR 3259 fog repair). Off, the native bank upload path keeps its
//   frame memo, as before.
// - EDEN_NX2_PORT_GPUSPLIT_FAST=1: GpuSplit raises the semaphore wait lists to 4096, reserves the
//   unflushed range, fast-paths ForEachDeviceRange through GpuToCpuSpan, moves the engine and CB
//   flushes to slow paths, drops the seq_cst fences of RaisePlayedAfterConsumed, and shortens the
//   back loop spin and end-of-batch reload. Off, the base limits and loops hold.
// - EDEN_NX2_PORT_FRONT_FAST=1: the front constant-buffer writes take the single-pass state write
//   and the single-page inline copy, compute macro calls buffer their parameters, DmaPusher tests
//   GpuToCpuSpan for GPU-written command memory, and the puller acquire check reads the span.
//   Off, the per-word and per-page paths hold.
// - EDEN_NX2_PORT_QUERY_SPAN=1: the rasterizer passes query sync targets as a span and collects
//   them in a small vector. Off, it builds a vector and passes a pointer, as before.
inline std::atomic<bool> g_deferred_render{false};
inline std::atomic<bool> g_gpusplit_fast{false};
inline std::atomic<bool> g_front_fast{false};
inline std::atomic<bool> g_query_span{false};
inline std::atomic<bool> g_vertex_dirty_keep{false};
inline std::atomic<bool> g_render_image_fix{false};
inline std::atomic<bool> g_post_render_callback{false};
inline std::atomic<bool> g_stream_extend_tick{false};
inline std::atomic<bool> g_back_light_boundary{false};
inline std::atomic<bool> g_uniform_keep_shrink{false};
inline std::atomic<bool> g_payload_page_tag{false};
inline std::atomic<bool> g_payload_cache_guard_skip{false};
inline std::atomic<bool> g_vertex_repack_mask{false};
inline std::atomic<bool> g_depth_only_history{false};
inline std::atomic<bool> g_paced_image_destroy{false};
inline std::atomic<bool> g_ssbo_writes_sized{false};
inline std::atomic<bool> g_front_skip_same{false};
inline std::atomic<bool> g_plays_read_downloads{true};
// SPEC 29, #153: the rest of Lichii PR 3172 (zortos293/Lichii nx2 455fa1a876). Each behaviour
// keeps its own switch, off by default, and ReadSwitch reads all of them at start:
// - EDEN_NX2_PORT_UNLENT_LIST_COPIES=1: an unlent dispatch takes its list-page copies by value and
//   GPURender records them inside the dispatch, with no speculative early downloads.
// - EDEN_NX2_PORT_VERTEX_SHADOW=1: GPURender shadows bound vertex buffers and rebinds only the
//   enabled slots missing in a new command-buffer epoch, instead of dirtying all slots per draw.
// - EDEN_NX2_PORT_FOLLOWER_FAST=1: the follower ring is 4 MiB, GPURender polls 4 us, the ring
//   stores are seq_cst, and the back checks RenderPending once per batch.
// - EDEN_NX2_PORT_SOFT_RELEASE_FAST=1: an acquire not met on the back skips its drain and fence
//   release while soft releases are on.
inline std::atomic<bool> g_unlent_list_copies{false};
inline std::atomic<bool> g_vertex_shadow{false};
inline std::atomic<bool> g_follower_fast{false};
inline std::atomic<bool> g_soft_release_fast{false};
inline std::atomic<bool> g_uniform_delta_port{false};
inline std::atomic<bool> g_posted_ops{false};
inline std::atomic<bool> g_sync_fast{false};
inline std::atomic<bool> g_try_mem_change{false};
inline std::atomic<bool> g_host_ptr{false};
inline std::atomic<bool> g_cb_page{false};
inline std::atomic<bool> g_seq_cst{false};
inline std::atomic<bool> g_inval_single_pass{false};
inline std::atomic<bool> g_front_slow{false};
inline std::atomic<bool> g_cbuf_ranges{false};
inline std::atomic<bool> g_atomic_read_ranges{false};
inline std::atomic<bool> g_hle_sent{false};
inline std::atomic<bool> g_recheck_gen{false};
inline std::atomic<bool> g_cb_data{false};
inline std::atomic<bool> g_dynamic_states_fast{false};
inline std::atomic<bool> g_back_macro_kind{false};
inline std::atomic<bool> g_rt_failed_cache{false};
// SPEC 29, #154: the rest of Lichii b3a4dd6cf4 (PR 3190). Each behaviour keeps its own switch,
// off by default, and ReadSwitch reads all of them at start:
// - EDEN_NX2_PORT_BACK_IDLE_BATCH=1: the back checks for an idle hook request every 16 entries of
//   a batch and once after it, and every 32 spin iterations while it waits.
// - EDEN_NX2_PORT_INLINE_COLLECT=1: an inline upload opens its arena collector only in the paths
//   that touch the buffer cache.
// - EDEN_NX2_PORT_CB_SAME_PAGE=1: a constant buffer write inside one cached device page compares
//   against that page and skips an unchanged write.
inline std::atomic<bool> g_back_idle_batch{false};
inline std::atomic<bool> g_inline_collect{false};
inline std::atomic<bool> g_cb_same_page{false};
// SPEC 29, #156: the arena clock, the GPU page TLB and the memos of Lichii 6e429eb4c3
// (zortos293/Lichii nx2, PR 3217). Each behaviour keeps its own switch, off by default, and
// ReadSwitch reads all of them at start:
// - EDEN_NX2_PORT_ARENA_FAST=1: the buffer arena clock serves Now() inline and Buffer::MarkUsage
//   caches the mapped cursor and the known GPU tick for four stamps, with ArenaClock::Mapped and
//   TickAt reading them.
// - EDEN_NX2_PORT_GPU_TLB=1: uniform, index and vertex buffer binds translate through a 64-entry
//   GPU page TLB in the channel, and a vertex bind that matches the bound vertex buffer skips the
//   buffer lookup.
// - EDEN_NX2_PORT_SSBO_PAGE=1: SSBO descriptor reads and owed-table checks go through a 4-slot
//   GPU page to host pointer memo.
// - EDEN_NX2_PORT_CLEAN_UPLOAD=1: UploadModifiedMemory remembers a range it proved clean at the
//   tracker's CPU dirty serial and skips it while that serial holds.
// - EDEN_NX2_PORT_FOLLOWER_FREED=1: the follower's Reserve reads the freed count through a cached
//   value and reloads it only when the cached value says the ring is full.
// - EDEN_NX2_PORT_BACK_WAIT_ONCE=1: the back hands ring space back once for a front wait target,
//   not on every entry at or past it.
inline std::atomic<bool> g_arena_fast{false};
inline std::atomic<bool> g_gpu_tlb{false};
inline std::atomic<bool> g_ssbo_page{false};
inline std::atomic<bool> g_clean_upload{false};
inline std::atomic<bool> g_follower_freed{false};
inline std::atomic<bool> g_back_wait_once{false};
// SPEC 29, #157: the write serials of Lichii 53e049bf50 (zortos293/Lichii nx2, PR 3229). Off by
// default, read once at start:
// - EDEN_NX2_PORT_WRITE_SERIAL=1: the memory tracker counts CPU writes apart from tracked engine
//   writes, and CleanSince answers whether a range stayed clean since a saved serial pair. Off,
//   CleanSince always answers false.
inline std::atomic<bool> g_write_serial{false};
// SPEC 29, #158: the rest of Lichii 05c43ff125 (zortos293/Lichii nx2, PR 3231). Off by default,
// read once at start:
// - EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK=1: the tracker counts GPU modified changes in a serial,
//   and BindHostVertexBuffers returns early when the vertex state and the tracker serials hold.
// - EDEN_NX2_PORT_NOTE_TRACKED_WRITE=1: the tracker's NoteTrackedWrite records a tracked write
//   and bumps the tracked and CPU serials, and an inline memory upload calls it. Off,
//   NoteTrackedWrite does nothing.
// - EDEN_NX2_PORT_WAIT_UNTIL_ON_ENGINE=1: an acquire held back by a queued write waits only for
//   that write's target on GPUBack and re-checks without a drain, and an at-least release whose
//   word already matches settles without a drain. Off, both drain as before.
// - EDEN_NX2_PORT_GPU_CHANGED=1: the graphics back handle cache keeps its resolved handles over
//   a GPU dirty serial change and revalidates only the watched constant buffer spans. Off, the
//   back reads handles again as before.
// - EDEN_NX2_PORT_CUR_DEL=1: the back reads BufferDeletions once after the buffer updates and
//   stores the new serial in its cache. Off, the pre-PR two-read update runs when the cache is on.
inline std::atomic<bool> g_vertex_bind_fast_check{false};
inline std::atomic<bool> g_note_tracked_write{false};
inline std::atomic<bool> g_wait_until_on_engine{false};
inline std::atomic<bool> g_gpu_changed{false};
inline std::atomic<bool> g_cur_del{false};
/// EDEN_NX2_PORT_FAST_DRAW_MACRO_HLE=1: suppress outer Break(Reason::Method) for known HLE
/// macro start offsets that don't change fast-draw-relevant state.
inline std::atomic<bool> g_fast_draw_macro_hle{false};
/// EDEN_NX2_PORT_MEM_RUNS=1: MemoryManager reads, writes, flushes, dirty checks and invalidations
/// walk contiguous device runs and call the rasterizer once per run. Off, once per mapped page.
inline std::atomic<bool> g_mem_runs{false};
/// EDEN_NX2_PORT_WRITE_PREPASS_SKIP=1: an unsafe write skips its finish-read, stamp and prepare
/// pre-pass when neither download tracking nor write stamping applies.
inline std::atomic<bool> g_write_prepass_skip{false};
/// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH=1: the DMA pusher hands an increasing, non-increasing,
/// inline or increase-once macro command batch to the 3D front macro engine directly, the front
/// macro run reads the argument span without copying it, an increasing batch takes the fast state
/// loop, and the JIT macro run calls ExecuteRaw with the fast emit. Off, every batch goes through
/// the per-word DmaPusher call and the FrontRunMacro signature, as before.
inline std::atomic<bool> g_front_macro_dispatch{false};
/// EDEN_NX2_PORT_DMA_IDENTITY_REMAP: identity-remap DMA image copies use their element bytes per pixel.
inline std::atomic<bool> g_dma_identity_remap{false};
/// EDEN_NX2_PORT_DMA_PARTIAL_FLUSH: a partial pitch-to-block DMA copy flushes its destination
/// before the swizzle, and the pitch write span scales by the base bytes per pixel.
inline std::atomic<bool> g_dma_partial_flush{false};
/// EDEN_NX2_PORT_DMA_DEPTH_STENCIL_REJECT: DmaImageId rejects a non-packable Vulkan depth-stencil
/// or non-identity download before it arms dma_downloaded.
inline std::atomic<bool> g_dma_depth_stencil_reject{false};
/// EDEN_NX2_PORT_DMA_ROW_PADDING: async DMA buffer downloads keep the guest row padding.
inline std::atomic<bool> g_dma_row_padding{false};
/// EDEN_NX2_PORT_WORLD_RETIRE: a GPU-only sparse region publishes dirty tiles before teardown.
inline std::atomic<bool> g_world_retire{false};
/// EDEN_NX2_PORT_DMA_BYTE_ROTATE: D24S8 and S8D24 byte-rotate DMA downloads run on the GPU.
inline std::atomic<bool> g_dma_byte_rotate{false};
/// EDEN_NX2_PORT_DMA_CPU_ROTATE: the CPU fallback rotates only the rows a copy writes.
inline std::atomic<bool> g_dma_cpu_rotate{false};

[[nodiscard]] inline bool Parse(const char* name) noexcept {
    const char* const value = std::getenv(name);
    return value != nullptr && value[0] == '1';
}

[[nodiscard]] inline bool IsZero(const char* name) noexcept {
    const char* const value = std::getenv(name);
    return value != nullptr && value[0] == '0';
}

/// Called by VideoCore::CreateGPU. The frontend's LoadNx2Switches runs before it and puts every
/// nx2_switches.txt entry into the environment (Eglantine/src/lichii/nx2_switches.h), so a switch
/// set there takes effect from that point on.
inline void ReadSwitch() {
    g_phase9.store(Parse("EDEN_NX2_PORT_PHASE9"), std::memory_order_relaxed);
    g_phase10.store(Parse("EDEN_NX2_PORT_PHASE10"), std::memory_order_relaxed);
    g_phase11.store(Parse("EDEN_NX2_PORT_PHASE11"), std::memory_order_relaxed);
    g_phase12.store(Parse("EDEN_NX2_PORT_PHASE12"), std::memory_order_relaxed);
    g_phase13.store(Parse("EDEN_NX2_PORT_PHASE13"), std::memory_order_relaxed);
    g_phase14.store(Parse("EDEN_NX2_PORT_PHASE14"), std::memory_order_relaxed);
    g_frame_pacing.store(Parse("EDEN_NX2_PORT_FRAMEPACING"), std::memory_order_relaxed);
    g_perf_gpu.store(Parse("EDEN_NX2_PORT_PERF_GPU"), std::memory_order_relaxed);
    g_perf_caches.store(Parse("EDEN_NX2_PORT_PERF_CACHES"), std::memory_order_relaxed);
    g_backloop.store(Parse("EDEN_NX2_PORT_BACKLOOP"), std::memory_order_relaxed);
    g_page_tlb.store(Parse("EDEN_NX2_PORT_PAGE_TLB"), std::memory_order_relaxed);
    g_mem_fast.store(Parse("EDEN_NX2_PORT_MEM_FAST"), std::memory_order_relaxed);
    g_cube_gob.store(Parse("EDEN_NX2_PORT_CUBE_GOB"), std::memory_order_relaxed);
    g_native_layout.store(Parse("EDEN_NX2_PORT_NATIVE_LAYOUT"), std::memory_order_relaxed);
    g_read_trap_retention.store(Parse("EDEN_NX2_READ_TRAP_RETENTION"),
                                std::memory_order_relaxed);
    g_render_lock_park_verify.store(Parse("EDEN_NX2_RENDER_LOCK_PARK_VERIFY"),
                                    std::memory_order_relaxed);
    g_unlent_clear_keep_swizzles.store(Parse("EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES"),
                                       std::memory_order_relaxed);
    g_render_payload_guard.store(Parse("EDEN_NX2_RENDER_PAYLOAD_GUARD"),
                                 std::memory_order_relaxed);
    g_render_lock_order.store(Parse("EDEN_NX2_RENDER_LOCK_ORDER"), std::memory_order_relaxed);
    g_render_thread_off.store(IsZero("EDEN_NX2_PORT_RENDER_THREAD"), std::memory_order_relaxed);
    g_render_core.store(Parse("EDEN_NX2_PORT_RENDER_CORE"), std::memory_order_relaxed);
    g_back_quiet.store(Parse("EDEN_NX2_PORT_BACK_QUIET"), std::memory_order_relaxed);
    g_back_frame_boundary.store(Parse("EDEN_NX2_PORT_BACK_FRAME_BOUNDARY"),
                                std::memory_order_relaxed);
    g_payload_sync_skip.store(Parse("EDEN_NX2_PORT_PAYLOAD_SYNC_SKIP"), std::memory_order_relaxed);
    g_written_words.store(Parse("EDEN_NX2_PORT_WRITTEN_WORDS"), std::memory_order_relaxed);
    g_settled_ran.store(Parse("EDEN_NX2_PORT_SETTLED_RAN"), std::memory_order_relaxed);
    g_back_reload.store(Parse("EDEN_NX2_PORT_BACK_RELOAD"), std::memory_order_relaxed);
    g_fermi2d_dst.store(Parse("EDEN_NX2_PORT_FERMI2D_DST"), std::memory_order_relaxed);
    g_pack_one_word.store(Parse("EDEN_NX2_PORT_PACK_ONE_WORD"), std::memory_order_relaxed);
    g_direct_entries.store(Parse("EDEN_NX2_PORT_DIRECT_ENTRIES"), std::memory_order_relaxed);
    g_semaphore_page.store(Parse("EDEN_NX2_PORT_SEMAPHORE_PAGE"), std::memory_order_relaxed);
    g_acquire_cache_only.store(Parse("EDEN_NX2_PORT_ACQUIRE_CACHE_ONLY"),
                               std::memory_order_relaxed);
    g_cb_bind.store(Parse("EDEN_NX2_PORT_CB_BIND"), std::memory_order_relaxed);
    g_owed_flat.store(Parse("EDEN_NX2_PORT_OWED_FLAT"), std::memory_order_relaxed);
    g_stream_fast.store(Parse("EDEN_NX2_PORT_STREAM_FAST"), std::memory_order_relaxed);
    g_handle_cache.store(Parse("EDEN_NX2_PORT_HANDLE_CACHE"), std::memory_order_relaxed);
    g_span_read.store(Parse("EDEN_NX2_PORT_SPAN_READ"), std::memory_order_relaxed);
    g_flush_guard.store(Parse("EDEN_NX2_PORT_FLUSH_GUARD"), std::memory_order_relaxed);
    g_mem_tlb_large.store(Parse("EDEN_NX2_PORT_MEM_TLB_LARGE"), std::memory_order_relaxed);
    g_arena_tick64.store(Parse("EDEN_NX2_PORT_ARENA_TICK64"), std::memory_order_relaxed);
    g_stages_clean.store(Parse("EDEN_NX2_PORT_STAGES_CLEAN"), std::memory_order_relaxed);
    g_staging_unshared.store(Parse("EDEN_NX2_PORT_STAGING_UNSHARED"), std::memory_order_relaxed);
    g_note_pools_fast.store(Parse("EDEN_NX2_PORT_NOTE_POOLS_FAST"), std::memory_order_relaxed);
    g_ssbo_single_range.store(Parse("EDEN_NX2_PORT_SSBO_SINGLE_RANGE"),
                              std::memory_order_relaxed);
    g_inline_upload_skip.store(Parse("EDEN_NX2_PORT_INLINE_UPLOAD_SKIP"),
                               std::memory_order_relaxed);
    g_whole_usage.store(Parse("EDEN_NX2_PORT_WHOLE_USAGE"), std::memory_order_relaxed);
    g_front_macro_dispatch.store(Parse("EDEN_NX2_PORT_FRONT_MACRO_DISPATCH"),
                                 std::memory_order_relaxed);
    g_vertex_dirty_keep.store(Parse("EDEN_NX2_PORT_VERTEX_DIRTY_KEEP"), std::memory_order_relaxed);
    g_render_image_fix.store(Parse("EDEN_NX2_PORT_RENDER_IMAGE_FIX"), std::memory_order_relaxed);
    g_post_render_callback.store(Parse("EDEN_NX2_PORT_POST_RENDER_CALLBACK"),
                                 std::memory_order_relaxed);
    g_stream_extend_tick.store(Parse("EDEN_NX2_PORT_STREAM_EXTEND_TICK"),
                               std::memory_order_relaxed);
    g_back_light_boundary.store(Parse("EDEN_NX2_PORT_BACK_LIGHT_BOUNDARY"),
                                std::memory_order_relaxed);
    g_uniform_keep_shrink.store(Parse("EDEN_NX2_PORT_UNIFORM_KEEP_SHRINK"),
                                std::memory_order_relaxed);
    g_payload_page_tag.store(Parse("EDEN_NX2_PAYLOAD_PAGE_TAG"), std::memory_order_relaxed);
    g_payload_cache_guard_skip.store(Parse("EDEN_NX2_PAYLOAD_CACHE_GUARD_SKIP"),
                                     std::memory_order_relaxed);
    g_vertex_repack_mask.store(Parse("EDEN_NX2_PORT_VERTEX_REPACK_MASK"),
                               std::memory_order_relaxed);
    g_depth_only_history.store(Parse("EDEN_NX2_PORT_DEPTH_ONLY_HISTORY"),
                               std::memory_order_relaxed);
    g_paced_image_destroy.store(Parse("EDEN_NX2_PORT_PACED_IMAGE_DESTROY"),
                                std::memory_order_relaxed);
    g_ssbo_writes_sized.store(Parse("EDEN_NX2_SSBO_WRITES_SIZED"), std::memory_order_relaxed);
    g_front_skip_same.store(Parse("EDEN_NX2_FRONT_SKIP_SAME"), std::memory_order_relaxed);
    g_deferred_render.store(Parse("EDEN_NX2_PORT_DEFERRED_RENDER"), std::memory_order_relaxed);
    g_gpusplit_fast.store(Parse("EDEN_NX2_PORT_GPUSPLIT_FAST"), std::memory_order_relaxed);
    g_front_fast.store(Parse("EDEN_NX2_PORT_FRONT_FAST"), std::memory_order_relaxed);
    g_query_span.store(Parse("EDEN_NX2_PORT_QUERY_SPAN"), std::memory_order_relaxed);
    g_plays_read_downloads.store(!IsZero("EDEN_NX2_PORT_PLAYS_READ_DOWNLOADS"),
                                 std::memory_order_relaxed);
    g_unlent_list_copies.store(Parse("EDEN_NX2_PORT_UNLENT_LIST_COPIES"),
                               std::memory_order_relaxed);
    g_vertex_shadow.store(Parse("EDEN_NX2_PORT_VERTEX_SHADOW"), std::memory_order_relaxed);
    g_follower_fast.store(Parse("EDEN_NX2_PORT_FOLLOWER_FAST"), std::memory_order_relaxed);
    g_soft_release_fast.store(Parse("EDEN_NX2_PORT_SOFT_RELEASE_FAST"),
                              std::memory_order_relaxed);
    g_uniform_delta_port.store(Parse("EDEN_NX2_PORT_UNIFORM_DELTA"),
                               std::memory_order_relaxed);
    g_posted_ops.store(Parse("EDEN_NX2_PORT_POSTED_OPS"), std::memory_order_relaxed);
    g_sync_fast.store(Parse("EDEN_NX2_PORT_SYNC_FAST"), std::memory_order_relaxed);
    g_try_mem_change.store(Parse("EDEN_NX2_PORT_TRY_MEM_CHANGE"),
                           std::memory_order_relaxed);
    g_host_ptr.store(Parse("EDEN_NX2_PORT_HOST_PTR"), std::memory_order_relaxed);
    g_cb_page.store(Parse("EDEN_NX2_PORT_CB_PAGE"), std::memory_order_relaxed);
    g_seq_cst.store(Parse("EDEN_NX2_PORT_SEQ_CST"), std::memory_order_relaxed);
    g_inval_single_pass.store(Parse("EDEN_NX2_PORT_INVAL_SINGLE_PASS"),
                              std::memory_order_relaxed);
    g_front_slow.store(Parse("EDEN_NX2_PORT_FRONT_SLOW"), std::memory_order_relaxed);
    g_cbuf_ranges.store(Parse("EDEN_NX2_PORT_CBUF_RANGES"), std::memory_order_relaxed);
    g_atomic_read_ranges.store(Parse("EDEN_NX2_PORT_ATOMIC_READ_RANGES"),
                               std::memory_order_relaxed);
    g_hle_sent.store(Parse("EDEN_NX2_PORT_HLE_SENT"), std::memory_order_relaxed);
    g_recheck_gen.store(Parse("EDEN_NX2_PORT_RECHECK_GEN"), std::memory_order_relaxed);
    g_cb_data.store(Parse("EDEN_NX2_PORT_CB_DATA"), std::memory_order_relaxed);
    g_dynamic_states_fast.store(Parse("EDEN_NX2_PORT_DYNAMIC_STATES_FAST"),
                                std::memory_order_relaxed);
    g_back_macro_kind.store(Parse("EDEN_NX2_PORT_BACK_MACRO_KIND"), std::memory_order_relaxed);
    g_rt_failed_cache.store(Parse("EDEN_NX2_PORT_RT_FAILED_CACHE"), std::memory_order_relaxed);
    g_back_idle_batch.store(Parse("EDEN_NX2_PORT_BACK_IDLE_BATCH"),
                            std::memory_order_relaxed);
    g_inline_collect.store(Parse("EDEN_NX2_PORT_INLINE_COLLECT"), std::memory_order_relaxed);
    g_cb_same_page.store(Parse("EDEN_NX2_PORT_CB_SAME_PAGE"), std::memory_order_relaxed);
    g_arena_fast.store(Parse("EDEN_NX2_PORT_ARENA_FAST"), std::memory_order_relaxed);
    g_gpu_tlb.store(Parse("EDEN_NX2_PORT_GPU_TLB"), std::memory_order_relaxed);
    g_ssbo_page.store(Parse("EDEN_NX2_PORT_SSBO_PAGE"), std::memory_order_relaxed);
    g_clean_upload.store(Parse("EDEN_NX2_PORT_CLEAN_UPLOAD"), std::memory_order_relaxed);
    g_follower_freed.store(Parse("EDEN_NX2_PORT_FOLLOWER_FREED"), std::memory_order_relaxed);
    g_back_wait_once.store(Parse("EDEN_NX2_PORT_BACK_WAIT_ONCE"), std::memory_order_relaxed);
    g_write_serial.store(Parse("EDEN_NX2_PORT_WRITE_SERIAL"), std::memory_order_relaxed);
    g_vertex_bind_fast_check.store(Parse("EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK"),
                                   std::memory_order_relaxed);
    g_note_tracked_write.store(Parse("EDEN_NX2_PORT_NOTE_TRACKED_WRITE"),
                               std::memory_order_relaxed);
    g_wait_until_on_engine.store(Parse("EDEN_NX2_PORT_WAIT_UNTIL_ON_ENGINE"),
                                 std::memory_order_relaxed);
    g_gpu_changed.store(Parse("EDEN_NX2_PORT_GPU_CHANGED"), std::memory_order_relaxed);
    g_cur_del.store(Parse("EDEN_NX2_PORT_CUR_DEL"), std::memory_order_relaxed);
    g_dma_identity_remap.store(Parse("EDEN_NX2_PORT_DMA_IDENTITY_REMAP"), std::memory_order_relaxed);
    g_dma_partial_flush.store(Parse("EDEN_NX2_PORT_DMA_PARTIAL_FLUSH"), std::memory_order_relaxed);
    g_dma_depth_stencil_reject.store(Parse("EDEN_NX2_PORT_DMA_DEPTH_STENCIL_REJECT"),
                                     std::memory_order_relaxed);
    g_dma_row_padding.store(Parse("EDEN_NX2_PORT_DMA_ROW_PADDING"), std::memory_order_relaxed);
    g_world_retire.store(Parse("EDEN_NX2_PORT_WORLD_RETIRE"), std::memory_order_relaxed);
    g_dma_byte_rotate.store(Parse("EDEN_NX2_PORT_DMA_BYTE_ROTATE"), std::memory_order_relaxed);
    g_dma_cpu_rotate.store(Parse("EDEN_NX2_PORT_DMA_CPU_ROTATE"), std::memory_order_relaxed);
    g_fast_draw_macro_hle.store(Parse("EDEN_NX2_PORT_FAST_DRAW_MACRO_HLE"),
                                std::memory_order_relaxed);
    g_mem_runs.store(Parse("EDEN_NX2_PORT_MEM_RUNS"), std::memory_order_relaxed);
    g_write_prepass_skip.store(Parse("EDEN_NX2_PORT_WRITE_PREPASS_SKIP"),
                               std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase9() noexcept {
    return g_phase9.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase10() noexcept {
    return g_phase10.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase11() noexcept {
    return g_phase11.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase12() noexcept {
    return g_phase12.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase13() noexcept {
    return g_phase13.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool Phase14() noexcept {
    return g_phase14.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool FramePacing() noexcept {
    return g_frame_pacing.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool PerfGpu() noexcept {
    return g_perf_gpu.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool PerfCaches() noexcept {
    return g_perf_caches.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACKLOOP=1: GpuSplit's back loop inlines the wrap, engine, state and CbData
/// kinds, and the rasterizer keeps its clean pages in a 128-entry table. GpuSplit reads the switch
/// once when the back starts and the rasterizer reads it once at construction, like the other
/// port switches: a back and a rasterizer keep the value they read for their whole lifetime, so
/// flipping the switch mid-process changes neither.
[[nodiscard]] inline bool BackLoop() noexcept {
    return g_backloop.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PAGE_TLB=1: the 128-entry big-page TLB, the cached fast-draw parameter mask and
/// the aligned frame delta. Read once at start. Off, GpuToCpuAddress walks the page table for
/// every translation and the front asks IsFastDrawParameter for every write, as the base does.
[[nodiscard]] inline bool PageTlb() noexcept {
    return g_page_tlb.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_MEM_FAST=1: the MemoryManager cache-line split, the 256-entry small-page TLB,
/// the inline small copies and compare, the inline state block copy and the front-hold skip.
/// Read once at start. Off, GpuToCpuAddress keeps the big-page cache only, every copy is a
/// memcpy and the front looks for a channel on every macro, as the base does.
[[nodiscard]] inline bool MemFast() noexcept {
    return g_mem_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CUBE_GOB=1: a hinted cube array keeps the Maxwell GOB order.
[[nodiscard]] inline bool CubeGob() noexcept {
    return g_cube_gob.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_NATIVE_LAYOUT=1: the native GPU layout override keeps the Maxwell GOB order.
[[nodiscard]] inline bool NativeLayout() noexcept {
    return g_native_layout.load(std::memory_order_relaxed);
}

/// EDEN_NX2_READ_TRAP_RETENTION=1: keep the read trap bookkeeping across a recache and a map,
/// and drop it on an unmap.
[[nodiscard]] inline bool ReadTrapRetention() noexcept {
    return g_read_trap_retention.load(std::memory_order_relaxed);
}

/// EDEN_NX2_RENDER_LOCK_PARK_VERIFY=1: check the watched cache locks at a back join.
[[nodiscard]] inline bool RenderLockParkVerify() noexcept {
    return g_render_lock_park_verify.load(std::memory_order_relaxed);
}

/// EDEN_NX2_UNLENT_CLEAR_KEEP_SWIZZLES=1: an unlent clear keeps the viewport swizzle flag.
[[nodiscard]] inline bool UnlentClearKeepSwizzles() noexcept {
    return g_unlent_clear_keep_swizzles.load(std::memory_order_relaxed);
}

/// EDEN_NX2_RENDER_PAYLOAD_GUARD=1: a back-thread guest read waits for a posted payload write.
[[nodiscard]] inline bool PayloadGuard() noexcept {
    return g_render_payload_guard.load(std::memory_order_relaxed);
}

/// EDEN_NX2_RENDER_LOCK_ORDER=1: the payload guard never joins under a watched cache lock.
[[nodiscard]] inline bool RenderLockOrder() noexcept {
    return g_render_lock_order.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_RENDER_THREAD=0: the render thread is off whatever the render_thread setting says.
[[nodiscard]] inline bool RenderThreadOff() noexcept {
    return g_render_thread_off.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_RENDER_CORE=1: GPURender gets a physical core of its own on a large enough CPU.
[[nodiscard]] inline bool RenderCore() noexcept {
    return g_render_core.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_QUIET=1: a back idle hook request wakes the back while GPURender flushes.
[[nodiscard]] inline bool BackQuiet() noexcept {
    return g_back_quiet.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_FRAME_BOUNDARY=1: the OoT per-frame capture reset runs on GPUBack.
[[nodiscard]] inline bool BackFrameBoundary() noexcept {
    return g_back_frame_boundary.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PAYLOAD_SYNC_SKIP=1: a payload sync with no GPU buffer target does no copy.
[[nodiscard]] inline bool PayloadSyncSkip() noexcept {
    return g_payload_sync_skip.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WRITTEN_WORDS=1: Nx2MayBeGpuWritten scans the GPU-written bitmap a word at a
/// time. ReadSwitch runs at start, and Nx2MayBeGpuWritten reads the value once at its first call.
[[nodiscard]] inline bool WrittenWords() noexcept {
    return g_written_words.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SETTLED_RAN=1: an acquire settles a word whose queued write the back already ran.
[[nodiscard]] inline bool SettledRan() noexcept {
    return g_settled_ran.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_RELOAD=1: after an entry, the back reloads the published position when it
/// caught up with the batch it holds. A position that grew keeps the batch going; one that
/// stayed ends the batch, where the path after the loop hands the ring space back. Read once when
/// the back starts.
[[nodiscard]] inline bool BackReload() noexcept {
    return g_back_reload.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FERMI2D_DST=1: a 2D blit's destination is a placed cache write.
[[nodiscard]] inline bool Fermi2DDst() noexcept {
    return g_fermi2d_dst.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PACK_ONE_WORD=1: Writes::PackInto packs a single dirty word in one pass.
[[nodiscard]] inline bool PackOneWord() noexcept {
    return g_pack_one_word.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DIRECT_ENTRIES=1: a graphics draw collects its update entries into the back half.
[[nodiscard]] inline bool DirectEntries() noexcept {
    return g_direct_entries.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SEMAPHORE_PAGE=1: an acquire on a queue semaphore first page ignores shader stores.
[[nodiscard]] inline bool SemaphorePage() noexcept {
    return g_semaphore_page.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_ACQUIRE_CACHE_ONLY=1: an acquire that shader stores hold back waits, no drain.
[[nodiscard]] inline bool AcquireCacheOnly() noexcept {
    return g_acquire_cache_only.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CB_BIND=1: a front constant-buffer bind is sent as a CbBind entry and elided when repeated.
[[nodiscard]] inline bool CbBind() noexcept {
    return g_cb_bind.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_OWED_FLAT=1: the owed-word flat set holds 32 words. Read once when an OwedWords
/// is constructed, so a set keeps the limit it started with. It takes effect with
/// EDEN_NX2_PORT_PHASE10=1 only; without it, the overlap checks use the base path.
[[nodiscard]] inline bool OwedFlat() noexcept {
    return g_owed_flat.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_STREAM_FAST=1: a stream request that fits the current region takes the fast path.
[[nodiscard]] inline bool StreamFast() noexcept {
    return g_stream_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_HANDLE_CACHE=1: the back's handle programs read through the page-cached read.
[[nodiscard]] inline bool HandleCache() noexcept {
    return g_handle_cache.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SPAN_READ=1: ReadBlockUnsafe copies multi-page ranges through the page TLB
/// span. Off, every read outside one 4 KiB page takes ReadBlockImpl, as before.
[[nodiscard]] inline bool SpanRead() noexcept {
    return g_span_read.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FLUSH_GUARD=1: an unlent draw skips FlushCaching while no cached write waits.
[[nodiscard]] inline bool FlushGuard() noexcept {
    return g_flush_guard.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_MEM_TLB_LARGE=1: the page TLB grows to 512 big-page and 1024 small-page entries
/// with Fibonacci hashing, and a one-entry last-translation cache serves repeated translations.
/// Off, the TLB keeps its 128 and 256 entries, as before.
[[nodiscard]] inline bool MemTlbLarge() noexcept {
    return g_mem_tlb_large.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_ARENA_TICK64=1: with EDEN_NX2_PORT_ARENA_FAST=1, the buffer arena's fast clock
/// cache holds its mapped cursor and known GPU tick for 64 stamps instead of 16. Read once when
/// the buffer arena is built. Off, the cache keeps its 16-stamp window.
[[nodiscard]] inline bool ArenaTick64() noexcept {
    return g_arena_tick64.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_STAGES_CLEAN=1: ShaderCache::StagesClean reports whether the last valid
/// RefreshStages still describes the shader stages, and PipelineCache::CurrentGraphicsPipeline
/// keeps its current pipeline without refreshing the stages when the stages are clean. Off, the
/// lookup refreshes the stages and the key as before.
[[nodiscard]] inline bool StagesClean() noexcept {
    return g_stages_clean.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_STAGING_UNSHARED=1: a staging buffer pool built with unshared=true does not
/// share its stream buffer with the render threads. Read once when the pool is built. Off, the
/// unshared flag changes nothing and the base shared-pool rule answers, as before.
[[nodiscard]] inline bool StagingUnshared() noexcept {
    return g_staging_unshared.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_NOTE_POOLS_FAST=1: GpuSplit::NotePools bumps the cached TIC and TSC pool slots
/// when the same pool ranges are noted again. Off, every note walks the pool ranges, as before.
[[nodiscard]] inline bool NotePoolsFast() noexcept {
    return g_note_pools_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SSBO_SINGLE_RANGE=1: a storage binding clamped by a native or table pointer
/// whose aligned start stays in the pointer's 4 KiB page is known single-range, and
/// ResolveMultiRangeStorage returns without querying the virtual ranges. Read once when the
/// buffer cache is built. Off, every binding queries the virtual ranges, as before.
[[nodiscard]] inline bool SsboSingleRange() noexcept {
    return g_ssbo_single_range.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_INLINE_UPLOAD_SKIP=1: InlineMemoryFromGuest skips its second upload when
/// SynchronizeBuffer already uploaded the bytes, the range stays in one page and no GPU-modified
/// range covers it. Read once when the buffer cache is built. Off, every inline upload uploads
/// the bytes, as before.
[[nodiscard]] inline bool InlineUploadSkip() noexcept {
    return g_inline_upload_skip.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WHOLE_USAGE=1: a Vulkan buffer not uploaded for more than 64 stamps is tracked
/// as a whole buffer, and a range repeating one of the two last tracked ranges is not tracked
/// again. Off, every use tracks its range in the fine tracker, as before.
[[nodiscard]] inline bool WholeUsage() noexcept {
    return g_whole_usage.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FRONT_MACRO_DISPATCH=1: the DMA pusher dispatches macro command batches to the
/// 3D front macro engine directly, the front macro run reads its argument span without a copy,
/// and the JIT macro run uses ExecuteRaw with the fast emit. Off, the per-word dispatch and the
/// old front macro run stay, as before.
[[nodiscard]] inline bool FrontMacroDispatch() noexcept {
    return g_front_macro_dispatch.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_VERTEX_DIRTY_KEEP=1: an unlent clear keeps VertexBuffers and VertexInput on the
/// back's engine. The follower path now keeps both in every case (#199); kept for config
/// compatibility.
[[nodiscard]] inline bool VertexDirtyKeep() noexcept {
    return g_vertex_dirty_keep.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_RENDER_IMAGE_FIX=1: the render image cache serves only pipelines with no
/// storage images, so a written storage image never skips FillImageViews and MarkModification.
/// Off, a pipeline with storage images takes the cache when the count fits, as before.
[[nodiscard]] inline bool RenderImageFix() noexcept {
    return g_render_image_fix.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_POST_RENDER_CALLBACK=1: an async composite on the back, outside a terminal draw,
/// posts a callback into the follower ring instead of calling PostRender. Off, it calls
/// PostRender and trips its ASSERT, as before.
[[nodiscard]] inline bool PostRenderCallback() noexcept {
    return g_post_render_callback.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_STREAM_EXTEND_TICK=1: StreamRing::ExtendTick and StagingBufferPool::ExtendTick
/// extend regions allocated before a scheduler flush to the flush's tick, so the ring cannot
/// recycle them before the draw or dispatch tick completes. Off, both return without changes.
[[nodiscard]] inline bool StreamExtendTick() noexcept {
    return g_stream_extend_tick.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_LIGHT_BOUNDARY=1: the back's light frame tick calls OnBackFrameBoundary and
/// lands owed words, as the full tick does. Off, the light tick skips both, as before.
[[nodiscard]] inline bool BackLightBoundary() noexcept {
    return g_back_light_boundary.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_UNIFORM_KEEP_SHRINK=1: TickFrameLight clears uniform_keep.clean when the
/// uniform buffer skip cache size shrinks. Off, it keeps the old clean set, as before.
[[nodiscard]] inline bool UniformKeepShrink() noexcept {
    return g_uniform_keep_shrink.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PAYLOAD_PAGE_TAG=1: a posted payload write slot holds the device page number, and a
/// guard matches only its page (or a colliding slot's wildcard), so a page 16 MiB away does not
/// falsely wait. Off, every slot matches every page, as before.
[[nodiscard]] inline bool PayloadPageTag() noexcept {
    return g_payload_page_tag.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PAYLOAD_CACHE_GUARD_SKIP=1: BufferCache::ImmediateUploadMemory skips
/// GuardPendingPayload, which runs under buffer_cache.mutex and can deadlock against GPURender's
/// FenceManager::SignalOrdering. Off, the guard call stays, as before.
[[nodiscard]] inline bool PayloadCacheGuardSkip() noexcept {
    return g_payload_cache_guard_skip.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_VERTEX_REPACK_MASK=1: GPUBack computes the next vertex repack mask read-only
/// and lends a repacked draw before storing any mask. Off, it stores the mask first, as before.
[[nodiscard]] inline bool VertexRepackMaskPlan() noexcept {
    return g_vertex_repack_mask.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DEPTH_ONLY_HISTORY=1: a draw without color output takes history from its depth.
[[nodiscard]] inline bool DepthOnlyHistory() noexcept {
    return g_depth_only_history.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PACED_IMAGE_DESTROY=1: the sentenced image backlog is destroyed in paced frames.
[[nodiscard]] inline bool PacedImageDestroy() noexcept {
    return g_paced_image_destroy.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PLAYS_READ_DOWNLOADS=0: GPURender skips the read downloads it plays later, and an
/// unlent read plays its download before its query flush. Off, both wait and flush as before.
[[nodiscard]] inline bool PlaysReadDownloads() noexcept {
    return g_plays_read_downloads.load(std::memory_order_relaxed);
}

/// EDEN_NX2_SSBO_WRITES_SIZED=1: a written native compute binding takes the size the word after
/// its pointer states, not the 8 MiB bare range. Read once at start. Off, it keeps the bare range.
[[nodiscard]] inline bool SsboWritesSized() noexcept {
    return g_ssbo_writes_sized.load(std::memory_order_relaxed);
}

/// Whether a storage binding takes its stated size. DLSS passes keep their full range: the word
/// after their pointers is a parameter, not a size.
[[nodiscard]] constexpr bool SsboWritesSizedFor(bool switch_on, bool written, bool native,
                                                bool table, bool dlss) noexcept {
    return switch_on && written && native && !table && !dlss;
}

/// EDEN_NX2_PORT_UNLENT_LIST_COPIES=1: an unlent dispatch owns its list-page copies by value.
[[nodiscard]] inline bool UnlentListCopies() noexcept {
    return g_unlent_list_copies.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_VERTEX_SHADOW=1: GPURender shadows bound vertex buffers across command buffers.
[[nodiscard]] inline bool VertexShadow() noexcept {
    return g_vertex_shadow.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FOLLOWER_FAST=1: the follower's shorter render spin and seq_cst ring stores.
[[nodiscard]] inline bool FollowerFast() noexcept {
    return g_follower_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SOFT_RELEASE_FAST=1: an acquire not met on the back skips its drain.
[[nodiscard]] inline bool SoftReleaseFast() noexcept {
    return g_soft_release_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_UNIFORM_DELTA=1: constant buffer binds and inline writes are tracked while full
/// fast draws are off. Off, only full fast draws track them, as before.
[[nodiscard]] inline bool UniformDelta() noexcept {
    return g_uniform_delta_port.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_POSTED_OPS=1: payload writes and channel binds post to GPURender. Off, both are
/// lent, as before.
[[nodiscard]] inline bool PostedOps() noexcept {
    return g_posted_ops.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SYNC_FAST=1: HasSyncRequests reads the fence atomics before taking the mutex.
/// Off, it takes the mutex every call, as before.
[[nodiscard]] inline bool SyncFast() noexcept {
    return g_sync_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_TRY_MEM_CHANGE=1: a guest write skips the memory change fence while full fast
/// draws are off. Off, every write flags a memory change, as before.
[[nodiscard]] inline bool TryMemChange() noexcept {
    return g_try_mem_change.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_HOST_PTR=1: rasterizer download and write callbacks pass the host pointer they
/// already resolved. Off, they resolve it again, as before.
[[nodiscard]] inline bool HostPtr() noexcept {
    return g_host_ptr.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CB_PAGE=1: a single-page constant buffer write uses a cached device pointer.
/// Off, it translates each page, as before.
[[nodiscard]] inline bool CbPage() noexcept {
    return g_cb_page.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SEQ_CST=1: dirty page and download runway ordering uses seq_cst operations
/// without standalone fences. Off, the acquire and fence ordering stays, as before.
[[nodiscard]] inline bool SeqCst() noexcept {
    return g_seq_cst.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_INVAL_SINGLE_PASS=1: BackTakesInvalidation checks shader, image, query and
/// GPU-written pages in one pass. Off, it makes separate passes, as before.
[[nodiscard]] inline bool InvalSinglePass() noexcept {
    return g_inval_single_pass.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FRONT_SLOW=1: Front returns the live front on the fast path before calling
/// FrontSlow to build or refresh it. Off, every call takes FrontSlow, as before.
[[nodiscard]] inline bool FrontSlow() noexcept {
    return g_front_slow.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CBUF_RANGES=1: a compute pipeline records the fixed constant buffer byte ranges
/// its handles read, and an owed list word is checked only against those ranges. Off, it checks
/// the whole enabled constant buffers, as before.
[[nodiscard]] inline bool CbufRanges() noexcept {
    return g_cbuf_ranges.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_ATOMIC_READ_RANGES=1: deferred CPU read ranges use atomic loads and stores, and
/// FlushRegion skips the buffer cache lock for a clean range that cannot need a download. Off,
/// FlushRegion always takes the lock, as before.
[[nodiscard]] inline bool AtomicReadRanges() noexcept {
    return g_atomic_read_ranges.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_HLE_SENT=1: render view Pack updates each HLE word it sends in place. Off, it
/// copies all HLE words after packing, as before.
[[nodiscard]] inline bool HleSent() noexcept {
    return g_hle_sent.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_RECHECK_GEN=1: the post-fence invalidation recheck runs only when an image or
/// query filter generation moved since the first scan. Off, it always rechecks, as before.
[[nodiscard]] inline bool RecheckGen() noexcept {
    return g_recheck_gen.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CB_DATA=1: consecutive front constant buffer slot writes coalesce into one
/// CbData ring entry. Off, each write is a method entry, as before.
[[nodiscard]] inline bool CbData() noexcept {
    return g_cb_data.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DYNAMIC_STATES_FAST=1: UpdateDynamicStates returns early when no dirty flag in
/// the dynamic state mask is set and the pipeline blending state is clean. Off, it updates all
/// dynamic state on every draw, as before.
[[nodiscard]] inline bool DynamicStatesFast() noexcept {
    return g_dynamic_states_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_MACRO_KIND=1: the front records each macro start as front or back in a flat
/// vector and skips the back lookup for known front macros. Off, every macro asks the back lookup,
/// as before.
[[nodiscard]] inline bool BackMacroKind() noexcept {
    return g_back_macro_kind.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_RT_FAILED_CACHE=1: render target binding records a failed view so the next
/// update retries only when a failure happened. Off, every update looks for failed targets, as
/// before.
[[nodiscard]] inline bool RtFailedCache() noexcept {
    return g_rt_failed_cache.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FAST_DRAW_MACRO_HLE=1: suppress the outer Break(Reason::Method) for known HLE
/// macro start offsets (0x16d, 0x15b, 0x13e, 0x194, ...) that don't change fast-draw-relevant
/// state. Off, every macro emits a Method break as before.
[[nodiscard]] inline bool FastDrawMacroHle() noexcept {
    return g_fast_draw_macro_hle.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_IDLE_BATCH=1: the back checks for an idle hook request every 16 entries of
/// a batch and once after it, and every 32 spin iterations while it waits. Off, it checks after
/// every entry and every spin, as before.
[[nodiscard]] inline bool BackIdleBatch() noexcept {
    return g_back_idle_batch.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_INLINE_COLLECT=1: an inline upload on the back opens its arena collector only in
/// the buffer-cache paths that record, not around the lock-free path. Off, the collector stays
/// open around the whole upload, as before.
[[nodiscard]] inline bool InlineCollect() noexcept {
    return g_inline_collect.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CB_SAME_PAGE=1: a constant buffer write inside one cached device page compares
/// against that page and skips an unchanged write without a page walk. Off, the write takes the
/// memory manager match and pointer translation, as before.
[[nodiscard]] inline bool CbSamePage() noexcept {
    return g_cb_same_page.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_ARENA_FAST=1: the arena clock serves Now() inline, ArenaClock::Mapped and
/// TickAt read the cached cursor, and Buffer::MarkUsage caches the mapped cursor and the known
/// GPU tick for four stamps. Read once when the buffer arena is built. Off, Now() asks the
/// scheduler when disabled, and MarkUsage checks IsFree on every stamp, as before.
[[nodiscard]] inline bool ArenaFast() noexcept {
    return g_arena_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_GPU_TLB=1: uniform, index and vertex buffer binds translate through a 64-entry
/// GPU page TLB and an unchanged vertex buffer binding skips the buffer lookup. Read once when
/// the buffer cache is built. Off, every bind walks the page table, as before.
[[nodiscard]] inline bool GpuTlb() noexcept {
    return g_gpu_tlb.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_SSBO_PAGE=1: SSBO descriptor reads and the owed-table check go through a 4-slot
/// GPU page to host pointer memo. Read once when the buffer cache is built. Off, every read
/// translates through the memory manager, as before.
[[nodiscard]] inline bool SsboPage() noexcept {
    return g_ssbo_page.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CLEAN_UPLOAD=1: UploadModifiedMemory remembers a range it proved clean at the
/// tracker's CPU dirty serial and skips it while that serial holds. Read once when the buffer
/// cache is built. Off, every upload walks the tracker, as before.
[[nodiscard]] inline bool CleanUpload() noexcept {
    return g_clean_upload.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FOLLOWER_FREED=1: the follower's Reserve reads the freed count through a cached
/// value and reloads it only when the cached value says the ring is full. Read once when the
/// follower is built. Off, every reserve loads the freed count, as before.
[[nodiscard]] inline bool FollowerFreed() noexcept {
    return g_follower_freed.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_BACK_WAIT_ONCE=1: the back hands ring space back once for each wait target the
/// front asks for, not on every entry at or past it. Read once when the back starts. Off, every
/// entry at or past the target hands back, as before.
[[nodiscard]] inline bool BackWaitOnce() noexcept {
    return g_back_wait_once.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WRITE_SERIAL=1: the memory tracker answers CleanSince from its write serials.
/// Read once when a tracker is built. Off, CleanSince always answers false, so every range reads
/// as dirty.
[[nodiscard]] inline bool WriteSerial() noexcept {
    return g_write_serial.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_VERTEX_BIND_FAST_CHECK=1: the memory tracker answers GpuDirtySerial and bumps it
/// on every GPU modified change, and BindHostVertexBuffers returns early when the vertex bind
/// state and the tracker serials hold. Read once when a tracker and a buffer cache are built. Off,
/// GpuDirtySerial reads 0 and BindHostVertexBuffers does not skip.
[[nodiscard]] inline bool VertexBindFastCheck() noexcept {
    return g_vertex_bind_fast_check.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_NOTE_TRACKED_WRITE=1: NoteTrackedWrite records a tracked write in the write
/// ring and bumps the tracked and CPU serials, and an inline memory upload calls it. Read once
/// when a tracker is built. Off, NoteTrackedWrite does nothing.
[[nodiscard]] inline bool NoteTrackedWrite() noexcept {
    return g_note_tracked_write.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WAIT_UNTIL_ON_ENGINE=1: an acquire waits only for the queued write's target on
/// GPUBack and re-checks without draining, and an at-least release whose word already matches
/// settles without draining. Off, both drain as before.
[[nodiscard]] inline bool WaitUntilOnEngine() noexcept {
    return g_wait_until_on_engine.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_GPU_CHANGED=1: the graphics back handle cache survives a GPU dirty serial change
/// and revalidates only its watched constant buffer spans. Read once when a pipeline is built.
/// Off, the back resolves every handle on each draw, as before.
[[nodiscard]] inline bool GpuChanged() noexcept {
    return g_gpu_changed.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_CUR_DEL=1: the back reads BufferDeletions once after the buffer updates and
/// stores the new serial in its cache. Read once when a pipeline is built. Off, the pre-PR
/// two-read update runs when the back cache is on.
[[nodiscard]] inline bool CurDel() noexcept {
    return g_cur_del.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_IDENTITY_REMAP: identity-remap DMA image copies use their element bytes per pixel.
[[nodiscard]] inline bool DmaIdentityRemap() noexcept {
    return g_dma_identity_remap.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_PARTIAL_FLUSH: a partial pitch-to-block DMA copy flushes its destination
/// before the swizzle, and the pitch write span scales by the base bytes per pixel.
[[nodiscard]] inline bool DmaPartialFlush() noexcept {
    return g_dma_partial_flush.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_DEPTH_STENCIL_REJECT=1: DmaImageId rejects a non-packable depth-stencil or
/// non-identity download before it arms dma_downloaded. Read once at start.
[[nodiscard]] inline bool DmaDepthStencilReject() noexcept {
    return g_dma_depth_stencil_reject.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_ROW_PADDING: async DMA buffer downloads keep the guest row padding.
[[nodiscard]] inline bool DmaRowPadding() noexcept {
    return g_dma_row_padding.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WORLD_RETIRE: a GPU-only sparse region publishes its dirty tiles before teardown.
[[nodiscard]] inline bool WorldRetire() noexcept {
    return g_world_retire.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_BYTE_ROTATE: D24S8 and S8D24 byte-rotate DMA downloads run on the GPU.
[[nodiscard]] inline bool DmaByteRotate() noexcept {
    return g_dma_byte_rotate.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DMA_CPU_ROTATE: the CPU fallback rotates only the rows a copy writes.
[[nodiscard]] inline bool DmaCpuRotate() noexcept {
    return g_dma_cpu_rotate.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_PERF_COMMON=1: the performance-common paths, read from the environment once.
[[nodiscard]] inline bool PerfCommon() noexcept {
    static const bool enabled = Parse("EDEN_NX2_PORT_PERF_COMMON");
    return enabled;
}

/// EDEN_NX2_FRONT_SKIP_SAME=1: the split front drops a plain state register write whose value
/// equals the value the register already holds. Side-effect registers always pass. Off by default,
/// so every register write reaches the back as before.
[[nodiscard]] inline bool FrontSkipSame() noexcept {
    return g_front_skip_same.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_DEFERRED_RENDER=1: GPUBack defers small uniform buffers and graphics handle
/// slices to GPURender through the render uniform pool and the inline snapshot ring, with every
/// snapshot copied on GPUBack. Off, GPUBack binds and resolves synchronously, as before.
[[nodiscard]] inline bool DeferredRender() noexcept {
    return g_deferred_render.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_GPUSPLIT_FAST=1: GpuSplit limits, fast range walk and back loop changes.
[[nodiscard]] inline bool GpuSplitFast() noexcept {
    return g_gpusplit_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_FRONT_FAST=1: front constant-buffer, compute macro, DmaPusher and puller paths.
[[nodiscard]] inline bool FrontFast() noexcept {
    return g_front_fast.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_QUERY_SPAN=1: the rasterizer query sync targets travel as a span.
[[nodiscard]] inline bool QuerySpan() noexcept {
    return g_query_span.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_MEM_RUNS=1: MemoryManager walks contiguous device runs for reads, writes and
/// flushes.
[[nodiscard]] inline bool MemRuns() noexcept {
    return g_mem_runs.load(std::memory_order_relaxed);
}

/// EDEN_NX2_PORT_WRITE_PREPASS_SKIP=1: an unsafe write skips its pre-pass when nothing tracks it.
[[nodiscard]] inline bool WritePrepassSkip() noexcept {
    return g_write_prepass_skip.load(std::memory_order_relaxed);
}

} // namespace VideoCore::PortSwitches
