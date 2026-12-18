# Swap for the guest's memory

Status, 2026-11-23: implemented in `src/guest_memory_service.inc`, on by default, tested with
Mario Kart World and Ocarina of Time on a PS5 Pro. `"swap_file": false` under `"performance"` turns
it off for every game, as does `EDEN_SWAP=0` in `env.txt` for the whole run.

The per-game **Swap file** switch is part of the #3166 port (ticket #55). It appears only with
`EDEN_NX2_PORT_PERF_COMMON=1` in `env.txt`, which is off by default: with the switch on, Settings >
Performance (for every game) or a game's own settings turn the store off for that session
(`eden_swap_session`). A global `"swap_file": false` still wins over a game's own `true`: the two
are combined with AND. With it off, the base rule above applies.

Swap here is a store on the console's storage, built the way PS5_Lichii's is: found by its
contents, kept between sessions, written once per slot while its session runs. (This branch's first
design was a file per session with a ledger of its writes. Its numbers are kept under
[Results](#results), as what the store is compared with.)

Mario Kart World's crashes turned out to have two causes, and the first is one no swap can
cover. Both are described under [Mario Kart World](#mario-kart-world-two-causes).

In short, on a PS5 Pro: Mario Kart World, which ended early on every try, runs 30-minute
sessions at 31 FPS with 2.2 to 2.5 GiB written to the storage (3 of 3; the first half hours of
3 longer sessions wrote 2 to 3 GiB). Without swap the same session ends after 10 minutes. Its first races
(5 minutes), Ocarina of Time and Donkey Kong Bananza write nothing. An hour is at the pool's
edge: one session ran it (7 GiB written, slower in its second half) and one ended at 53
minutes. The store holds 16 GiB at most and starts over once a day at most, so 16 GiB a day is
the most the storage takes: more than two hours of Mario Kart World, after which its long
sessions end early again for the rest of the day. The numbers are under [Results](#results).

## What it is for

The guest's memory, the driver's GPU memory and Eden's heap share one pool of direct memory
(13,440 MiB with PS5 Pro memory, about 1.2 GB less without). When the pool runs out, an allocation
fails and the session ends.

The guest memory service already packs slots (2 MiB pieces of the guest's memory) with LZ4 when the
pool is short. That gives back only what LZ4 saves. Texture, model and sound data does not compress,
and a game keeps a lot of it once the GPU has its copy. The swap store gives those slots somewhere
to go: the console's internal storage. A slot that goes there gives its 2 MiB block back to the
pool. The next access reads it back.

## The store

The storage's flash wears with every byte written, so the design starts from the writes. The
store is the one PS5_Lichii uses (mihawk, `codeberg.org/mihawk/PS5_Lichii`, `Ps5SwapOpen` and
`Ps5SwapOut` in its `src/common/host_memory.cpp`): the same two files in the same format, with
the same hash and the same lookup, so that a store written by one opens in the other. The
reasons it is cheap on the storage are the same:

- **Found by contents.** `store.bin` in `/data/eglantineps5/cache/swap/` is slots of 64 KiB, and
  `index.bin` the hashes of their contents in slot order. 64 KiB that are to go are hashed, looked
  up, and compared byte for byte with the slot the hash names. What the store holds already costs
  no write, wherever it was in the guest's memory when it was written.
- **Kept between sessions.** A game's own data, loaded as it was the last time, is found there
  again in every later session. (With Lichii's pass, see below: of the 501 MiB one Ocarina of
  Time session wrote, the next found 480.)
- **Never rewritten while its session runs.** A slot of the store is written once. The store only
  grows, up to `EDEN_SWAP_MIB` (16 GiB), and what a session wrote is what the store grew by. With
  `EDEN_SWAP_REUSE=1` a full store writes a new unit into a slot an earlier session left and that no
  page of this session holds: then it neither grows nor writes that slot again this session (see
  [A store that starts full](#a-store-that-starts-full)).
- **A budget.** At most `EDEN_SWAP_BURST_MIB` at once, refilled at `EDEN_SWAP_RATE_MIB_HOUR`.
- **Room left.** The store does not grow into the last `EDEN_SWAP_KEEP_FREE_MIB` of the storage.

A slot of the guest's memory is 2 MiB here, where a unit of Lichii's is 64 KiB. It goes as 32
units, each found or appended on its own, and a unit of zeroes takes no slot of the store. The
new ones go in one write, side by side: a write costs about 5 ms on the console's storage
whatever its size (see [an hour of Mario Kart World](#mario-kart-world-an-hour)). With
`EDEN_SWAP_DATA_BATCH=1` the bytes of several slots that one call appends go in one write as well
(up to 8 MiB a call): they are side by side in `store.bin`, so the fixed cost of the write is
divided between them. A slot that comes back is *Clean*: read-only, and where its units are stays
known, so giving its block up again needs neither a lookup nor a write. Only a write to it forgets
that, and then the units the write left alone are found again by their contents.

**Last-hit markers.** With `EDEN_SWAP_LAST_HIT=1` the store also keeps `last-hit.bin`, next to
`store.bin` and `index.bin`: one 4-byte marker for each 64 KiB unit, the number of the session that
last found or appended it. A marker of 0 is a unit that no session with the switch on has found or
appended yet. `session` in the same folder holds the number, and it grows at every start. The
markers tell a later copy at launch which units are hot. They are metadata for that copy: a lookup
never reads them, so `store.bin` and `index.bin` keep Lichii's format and a store written by
either side still opens in the other. The switch is off by default. `tools/check-swap-time.py
--index index.bin --last-hit last-hit.bin` rejects a marker file shorter or longer than its index,
or a marker ahead of the earliest session in the `EDEN_SWAP_LAST_HIT` report lines. A malformed
report line is a defect of its own, and the session checks then do not run.

Three things are not as in Lichii, each because of a measurement on this port:

- **Slots go when an allocation has failed, not before.** Lichii's packing pass sends every unit
  nothing has touched for a pass and that will not pack. Here that is `EDEN_SWAP_PASS=2`. With
  it Mario Kart World wrote 648 MiB in its first five minutes, where no allocation fails and
  nothing needs to be written; the game then wrote 711 of 824 such slots again within the
  session, the budget was gone when a track's load needed it, and two 30-minute sessions of two
  ended early (after 22 and 29 minutes). A touch brings back 2 MiB here and 64 KiB there, so
  sending ahead of need costs more here than it does there. The pass packs in memory as before;
  a request for memory after a failed allocation sends to the store what the pool lacks.
  Ocarina of Time is the other kind of game: with the pass writing it kept its frame rate, and
  its second session had 0.9 GB of its memory in the store, for 501 and 497 MiB written in the
  two sessions. It does not need that memory in any run made here, so nothing is written for it
  either.
- **1 GiB at once and 8 GiB an hour**, where Lichii has 512 MiB and 4 GiB. With those and slots
  going on request only, a Mario Kart World session ran out of budget at its second large load
  and ended after 29 minutes 48 seconds.
- **A store that is nearly full starts over** at the next launch, once a day at most: one with
  less than a quarter of its size left (`EDEN_SWAP_START_OVER_HOURS`; `started` in its folder
  holds when it last did). Lichii's takes nothing new once it is full. Mario Kart World's memory
  differs from session to session (a third of what a session sends is found again in the next),
  so it fills 16 GiB in a couple of hours of play and would then have no store left to
  send anything new to. A session that starts with less than a quarter of the store left is one
  that ends at its next large need, which is why the store does not wait until it is full.

The memory step before the store is this port's own too: LZ4 on a whole slot, kept in memory at
60% or less, where Lichii has zstd on each 64 KiB unit, kept at 75% or less. What that would
change is measured under [What could lower the writes further](#what-could-lower-the-writes-further).

From this branch's first design, because they choose what goes:

- **Memory first.** A slot that compresses to 60% or less goes to the packed store in memory.
- **Only slots nothing touches.** While the pool is short the scanner takes all access away from
  slots that have not been written for 8 s (the *Idle* state: the block stays, only its protection
  changes). A slot the game or the emulator touches faults once and is left alone for longer each
  time, up to 40 s. Only slots still Idle after 2 s are taken. When there are none, the request
  gets nothing: the game's working memory never goes to the store.
- **Only what the pool lacks.** A request names all its taker needs: the driver asks for the
  whole 560 MiB of one texture array when Mario Kart World loads a track, and again at each of
  its tries. Only what the pool does not have free is taken from the guest (no less than 64 MiB).
- **The whole ask in pieces, with the switch.** `EDEN_CRAM_RECOVER_PIECES=1` makes a recovery take
  the whole ask even when the pool already holds part of it in 2 MiB pieces. Packing that falls
  short then goes on to the store, and the failed allocation is retried at most three times. The
  driver's allocator takes those pieces (`tools/patch-radv-pieces.py` prints its pieces line after
  a successful allocation), so no one run must cover the allocation. The recover line then names
  the ask, the largest free run before and after, and the MiB written (`issue #18`).
- **Memory the game reuses goes last.** The scanner counts each time a slot is written again
  after 30 s or more unwritten. Slots never counted go first, the longest unwritten first; the
  others only when a request would otherwise get nothing (`EDEN_SWAP_LAST_RESORT=0`: never).
- **Why `last_resort` can stay 0.** Every step of a request takes Idle slots only, the last
  resort too: it is the step for Idle slots the game reuses, not for memory in use. In the
  Ocarina of Time session that ended at 7,096 s the last requests reported `candidates=0`
  (`recover_try asked=104MiB pool_free=38MiB`), with `idle_now=44MiB` and 720 Own slots held: no
  step had a slot to take. `EDEN_SWAP_LAST_RESORT_PROBE_S` makes such a request probe slots the
  scanner's rule still leaves alone. How many of the 720 slots were unwritten was not recorded.
- **The keeper** holds 512 MiB of the pool free with what costs no write: slots that compress,
  and slots whose bytes the store holds. With `EDEN_SWAP_KEEPER_YIELD=1` it also gives
  `pack_mutex` up between two slots when a thread waits for it.

| Switch (`env.txt`) | Default | Meaning |
|---|---|---|
| `EDEN_SWAP` | `1` | `0`: no swap store for the whole run (also `"swap_file": false` in the settings file, which wins over a game's own choice; with `EDEN_NX2_PORT_PERF_COMMON=1`, the launcher's **Swap file** chooses per game, `eden_swap_session`) |
| `EDEN_SWAP_MIB` | 8192 | Most the store may hold (16384 at most) |
| `EDEN_SWAP_BURST_MIB` | 1024 | Most that may be written at once |
| `EDEN_SWAP_RATE_MIB_HOUR` | 8192 | Refill of the burst, per hour |
| `EDEN_SWAP_START_OVER_HOURS` | 24 | A store with less than a quarter of its size left starts over at a launch this long after it last did; `0`: never (Lichii's way) |
| `EDEN_SWAP_REUSE` | 0 | `1`: when the store has no room for a new unit, the unit goes into a slot an earlier session left and that no page of this session holds, and that slot's bytes and hash are written again. Both swap-outs take it, the slot's own and the pack's units. A memo entry that names a store slot is dropped at the start. The content an earlier session left stays found until a reuse writes over its slot. `store.bin` and `index.bin` keep their format and their size. The start line `EDEN_SWAP_REUSE on` names `free_slots` (the slots of earlier sessions no page holds), `carried` and `cap`. See [A store that starts full](#a-store-that-starts-full). Not measured on the console yet |
| `EDEN_SWAP_HOT_COPY` | 0 | `1`: a store that starts over keeps its hot units instead: they are copied into a new pair, most recently hit first, up to `EDEN_SWAP_MIB`, and the pair replaces the old one. Needs `EDEN_SWAP_LAST_HIT=1` |
| `EDEN_SWAP_COPY_REPORT` | 0 | `1`: the launch copy's line also names `copy_bytes` and `copy_ms`. Needs `EDEN_SWAP_HOT_COPY=1` to print a copy |
| `EDEN_SWAP_HIT_REPORT` | 0 | `1`: the `EDEN_SWAP now` line also names `hash_hit_pct` and `store_growth_mib` |
| `EDEN_SWAP_KEEP_FREE_MIB` | 1024 | Storage space the store does not grow into |
| `EDEN_SWAP_PASS` | 0 | `2`: the scanner's pass sends slots to the store ahead of need, with writes (Lichii's way); `1`: only those whose bytes the store holds |
| `EDEN_SWAP_LAST_RESORT` | 1 | `0`: memory the game reuses is never sent, and such a request gets nothing |
| `EDEN_SWAP_KEEPER` | 0 | `1`: the keeper may write too, once the pool has stayed short for 3 s |
| `EDEN_SWAP_KEEPER_YIELD` | 0 | `1`: the keeper gives `pack_mutex` up between two slots when a thread wants it, and the next tick carries on toward the same free target. A thread shows itself before it blocks on the lock, or while it tries the lock for up to half a second |
| `EDEN_SWAP_KEEPER_RUN_MIB` | 0 | A run in MiB. While the pool's largest free block is under it, the keeper carries on over its free mark, 64 MiB a call at most, until the pool has twice the mark free in 2 MiB pieces. `0`: the keeper stops at the mark. A run above `EDEN_CRAM_KEEP_FREE_MIB` now works: the keeper used to stop as soon as the largest free block reached the mark, whatever the run; it now goes on until that block is the run (still at most twice the mark in free pieces). With a run above the mark the keeper therefore packs, and with `EDEN_SWAP_KEEPER=1` writes, more than it did. Not measured on the console yet |
| `EDEN_RECOVER_DEADLINE_MS` | 0 | A time in ms for one failed allocation's whole recovery (`Eden::Recovery::Retry`), in place of its 4 s. The service gets what is left of it with each call (`eden_memory_recover_for`): it tries `pack_mutex` until then instead of blocking on it, and takes no further slot once the time is up. It then gives back its idle blocks and returns what it freed so far (`deadline=cut` on the `EDEN_CRAM_PACK recover` line; `recover_deadline_cuts` and `recover_lock_cuts` on the `EDEN_SWAP_TIME` line). The time is read between two slots of the candidate list and of the unit sweep, every 64 slots of the two probe loops, and before the store's start. The driver's trim, the candidate scan and sort, one slot's packing or write, a store's start that has begun, the slab compaction after a unit sweep, and the heap's trim after the call are not cut short, so the number is not a hard bound. A call that gives up at the lock prints no `recover` line. The lock is polled every 1 ms, with no place in a queue: under contention the call can lose the lock where a blocking wait would have won it. Values above 600000 count as 600000. A call that ends early frees less, so an allocation that a long call would have saved can fail. `0`: the 4 s are read only after each call returns. Not measured on the console yet |
| `EDEN_RECOVER_FIRST_HEADROOM_MIB` | 0 | A headroom in MiB (at most 4096) for the first try of one failed allocation's recovery (`Eden::Recovery::Retry`). That try asks the service once for the whole need (up to 1 GiB) plus the headroom, in place of the need clamped to 128 MiB plus 16 MiB. The tries after it are unchanged. The service still takes off what the pool has free in pieces for a request above 64 MiB. Risk: one longer call under `pack_mutex` on the thread that draws, more of the guest's idle memory packed, and more written to the swap store. Set `EDEN_RECOVER_DEADLINE_MS` with it to bound the call. The ending rule of 8 tries that brought all they asked counts the first try less often. Not measured on the console yet |
| `EDEN_PIPELINE_RECOVER_MS` | 0 | A time in ms for each request a failed pipeline build makes (`RecoverForPipelineRetry`, 64 MiB), by way of `eden_memory_recover_for`. Risk: a request that is cut brings less back, and a pipeline that fails all its tries draws nothing. `0`: no limit. Not measured on the console yet |
| `EDEN_HEAP_RECOVER_MS` | 0 | A time in ms for the request the `operator new` failure handler makes (`headless/main.cpp`, once a burst). Risk: a request that is cut and brings nothing back ends in `std::bad_alloc` where a longer call would have saved the allocation. `0`: no limit. Not measured on the console yet |
| `EDEN_JIT_RECOVER_MS` | 0 | A time in ms for each of the up to 3 requests a refused 16 MiB step of a JIT cache makes (`CommitCodeRange`, only with `EDEN_JIT_LAZY_CACHE=0`). The call holds `code_mutex`. Risk: a request that is cut and brings nothing back fails the step. `0`: no limit. Not measured on the console yet |
| `EDEN_SWAP_KEEPER_RUN_ADJACENT` | 0 | `1`, with `EDEN_SWAP_KEEPER_RUN_MIB`: the keeper's call for a run takes first the Idle slots whose blocks, with the free pieces between them, make the cheapest stretch of that length in the pool (the longest stretch when none is that long). Only the order of the candidates changes. A run forms only if no other taker gets the freed pieces first, and a slot that compresses may take a piece for the packed store. While the keeper may not write (`EDEN_SWAP_KEEPER=0`, or its first 3 s under the mark), a slot known to give nothing without a write counts as a piece in use, so no stretch is chosen that it would break. Not measured on the console yet |
| `EDEN_SWAP_RECOVER_RUN_ADJACENT` | 0 | `1`: every waiting request for memory (`Eden::Recovery::Retry` for a failed driver allocation, and the `eden_memory_recover` calls of a failed heap allocation, a pipeline build, and the code area's growth) orders its candidates the same way, toward one run of what the allocation asked. The pool is walked once a call as before (the walk that counted free pieces now also notes them). Only the order changes, so it cannot change what memory holds. The cost: the stretch's slots go ahead of the usual order (store-held first, longest unwritten first), so a call can write a slot where another would have gone without a write; and the driver takes the pool in 2 MiB pieces, so whether a run helps its allocation is not known. Not measured on the console yet |
| `EDEN_SWAP_LAST_RESORT_PROBE_S` | 0 | Seconds. A request that got less than it asked makes Idle the slots unwritten for that long, whatever their last touch: twice what the request lacks, once a second at most. Nothing is taken at once; a slot that stays untouched for `EDEN_CRAM_URGENT_IDLE_S` (2) is a candidate of the tries that follow. `0`: only the scanner's rule (5 to 40 s after a touch). The cost: a probed slot the game reads takes one fault and counts as one more touch (the scanner then leaves it alone longer), and a slot taken this way and read later must be unpacked. Not measured on the console yet |
| `EDEN_SWAP_LAST_RESORT_OWN_S` | 0 | Seconds. Experimental. A waiting request for memory (a failed driver allocation's, and also a failed heap allocation's, a pipeline build's, and the code area's growth) that still lacks memory after every step and the forced probe takes, at once, slots unwritten for that long (and Clean slots, which the store holds): each is made Idle and packed in the same call, to the packed store or, with a write down to the budget's last byte, to the swap store. At most what the request lacks and at most twice that in slots taken (a slot can go and give no block back), once a second, and inside `EDEN_RECOVER_DEADLINE_MS`. A Clean slot the game reads can be taken again each second, with one read from the store each time. Slots the GPU keeps are never taken, and a slot touched between the two moves is left. It prints `EDEN_CRAM_PACK last_resort_own`. Correct by reading, with no verify mode: it uses `ProbeSlot` then `PackSlot` unchanged, and `PackSlot` never depended on how long a slot was Idle. The risk is speed and one known hazard: unwritten is not unread, so memory the game reads is unpacked again at its next touch (a slow frame, more store writes, and the Mario Kart World thrash described in the code if it repeats); and a system call made on the game's behalf into a slot with no access fails, as for any Idle or Packed slot, now more likely. `0`: such a request gets nothing and the allocation fails. Not measured on the console yet |
| `EDEN_SWAP_FAULT_LAST_RESORT_OWN_S` | 0 | Seconds. Experimental (issue #197). The own-slot last resort for a written slot's fault handler: `HandleGuestWriteFault` locks the slot and calls `WaitForBlock`, which calls `RecoverMemory(2 * SparseSlot, false, false, 0, 0)` every 20 ms for up to 2 s. That call is neither a waiting request (`driver && wait`), so `EDEN_SWAP_LAST_RESORT_OWN_S` never ran for it, and with the pool nearly full, no Idle slot old enough and the guest holding its slots as Own, the wait failed and the refused write reached the SIGSEGV handler (Ocarina of Time in Castle Town, 2026-12-18: 3072 ms worst frame, largest free block 1 MiB, 0 slots refused by the store; 2026-12-19: the same refusal on the `GPUBack` thread at `0x83709f5040`, a host copy from `WriteReadDownloads` into guest slot `0x1B84`). The handler runs on any thread that writes guest memory, so the switch covers both the guest CPU and the renderer's host copies. With this switch set, that call takes Own slots unwritten for that long (and Clean slots) once a second, at most twice what it still lacks and inside the same bounds and risk as `EDEN_SWAP_LAST_RESORT_OWN_S`; it prints the same `EDEN_CRAM_PACK last_resort_own` line. The switch is read once and its gate is the pure `Eden::GuestMemory::FaultReclaim::OwnColdSeconds` (`src/fault_reclaim.h`). `0`: off, as before. Not measured on the console yet |
| `EDEN_SWAP_INDEX_BATCH` | 0 | `1`: one `index.bin` write for every slot a call that holds `pack_mutex` appends, instead of one for each slot. The data write of a slot still completes before the index write that names it. A crash between the data writes and the index write loses only those index entries: a slot with no index entry is never read |
| `EDEN_SWAP_HASH_RESOLVE` | 0 | `1`: a unit's hash is resolved in the index before `store.bin` is read. A hash the index does not name causes no read; one it names causes one, and the bytes are compared before the slot is reused. With `0` the lookup reads each slot the hash names, up to eight. The switch reads only the first of several slots that share one hash, so it trades the reuse of a later match for the one read; see `compare_reads` |
| `EDEN_SWAP_SECOND_HASH` | 0 | `1`: a slot whose bytes a compare read matched this session keeps a second hash in RAM (`SwapVerify::SecondHash` in `src/swap_verify.h`, a function other than the store's hash). A unit that matches such a slot on both hashes is equal to it, and no read of `store.bin` is made for it. A slot not verified this session still takes the compare read. The second hash is never written to disk, and the store's format does not change. It takes 2.25 MiB of the heap. `second_hash_skips` counts the reads it saved. Not measured on the console yet |
| `EDEN_SWAP_DATA_BATCH` | 0 | `1`: one `store.bin` write for the bytes of the slots a call that holds `pack_mutex` appends, up to 8 MiB; when the buffer fills, that write goes out and the call gathers more in it for the next write. The store only appends, so those slots land side by side. The call's data write completes before its index write, so the crash rule holds; with this switch on the index entries wait for it even with `EDEN_SWAP_INDEX_BATCH=0`. The on-disk format does not change |
| `EDEN_SWAP_WRITER` | 0 | `1`: one writer thread does every wait for the storage a swap-out costs. The thread that needs the memory queues the append and gives its slot up instead of waiting for the writes. The block goes back only after both writes, and the data write always comes before the index write: a crash loses at most index entries, never data a slot names. A reader of a slot the writer still holds waits for its data write |
| `EDEN_SWAP_PLAN` | 0 | `1`: `SwapOutSlot` takes the placement of its units from the pure planner in `src/swap_plan.h` (`Eden::SwapPlan::Plan`), under `pack_mutex`. The planner takes a slot table and returns the write plan: the victim, the store's offset for the new units, and each unit's place. It makes no console call, reads no guest's memory and touches no store. The call checks the plan against `SwapAppend`: the append's first slot must be the plan's offset + 1, and its count must be the plan's new units; a difference ends swapping for the session. The line then adds `plan_slots`, `plan_hit_units` and `plan_new_units` to `EDEN_SWAP_TIME`. The store's on-disk format does not change. Not measured on the console yet |
| `EDEN_SWAP_VICTIM` | 0 | `1`: the scanner's pack pass takes first the slots whose bytes the store holds (a hit writes no data), then the Idle rule's order (longest idle first), then the slots woken least (`touch_times`, a refault count). The order decides which slots the pass sends first; it does not change which slots may go. The line adds `hit_victims` and `cold_victims`, which count the slots the pass packed with and without such a hit, per interval. The store's on-disk format does not change. Not measured on the console yet |
| `EDEN_SWAP_UNIT_MAP` | 0 | `1`: a slot that goes in units keeps a map of its 32 units: where the store holds each unit's bytes (the store slot + 1, the zero unit, or nowhere) and whether a guest wrote it since. A unit no write reached goes out again from the place the map remembers: no zstd, no hash, no compare read, and no data write. A unit a guest wrote is worked out as before. A unit that came back from the store or the packed store for a read is mapped read-only, so its write faults and `UnitBack` marks it; a unit brought back by a write was marked then. The slot's lock covers the marking and the pack, so a write between the scan and the pack is either rewritten by that pack or stays due for the next. A place the store no longer holds (the store started over, or copied a slot to a new number) is dropped and counted, and the unit is worked out again. A slot the GPU's caches hold gets no map and is worked out as before. A unit the map reuses is not hashed or compared again, so damage to its store slot is not detected at pack time (run with the switch off to verify). The store's on-disk format does not change, and a store written with the switch on reads with the switch off. The line adds `unit_map_reused`, `unit_map_written`, `unit_map_on` and `unit_map_stale`. Not measured on the console yet |
| `EDEN_SWAP_LOG` | 0 | `1`: one `EDEN_SWAP_PASS` line per scanner pass |
| `EDEN_SWAP_TIMERS` | 0 | `1`: one `EDEN_SWAP_TIME` line next to each `EDEN_SWAP now` line, with the stage times, the keeper end reasons, and the longest `pack_mutex` wait. With the writer on, `queue_waits`, `queue_wait_ms` and `queue_wait_max_us` say how long appends waited for a free job. With the memo on, `memo_compress_skips`, `memo_hash_skips`, `memo_find_skips` and `memo_stale` say what the memo saved and caught |
| `EDEN_SWAP_MEMO` | 0 | `1`: a unit that was looked at and that nothing can have written since is not given to zstd, hashed, or looked up in the store again (see "The memo" below). `2`: the memo is kept but not used; every unit is worked out as with `0` and compared with its memo, and `memo_stale` counts the units that differed. PS5 only. Costs 8 bytes of the heap for each 64 KiB unit of the guest's range, and 12 for each slot |
| `EDEN_SWAP_MEMO_SLOT` | 0 | `1`, with `EDEN_SWAP_MEMO` at `1` or `2`: an Idle slot that is looked at to go to the store whole (`SwapOutSlot`: units off, or the fastmem window in use) keeps and uses the hash and the store slot of each of its units too. Without `EDEN_SWAP_MEMO` it does nothing. Risk: with `EDEN_SWAP_MEMO=1`, a memo kept across a write would name a store slot with other bytes; the slot's whole hash is still taken from its bytes when it goes, so its read back fails instead of giving wrong bytes silently. Run `EDEN_SWAP_MEMO=2` first (`memo_stale` must stay 0). Gain not measured. PS5 only. |
| `EDEN_SWAP_MEMO_PACK` | 0 | `1`, with `EDEN_SWAP_MEMO` at `1` or `2`: the memo keeps the packed size of a unit zstd packs. With `EDEN_SWAP_MEMO=1` such a unit is not given to zstd while its slot is only looked at; zstd packs it from its bytes when the slot or the unit does go, and a size that differs from the memo's leaves the slot as it is (`memo_stale`). With `2` the size is only compared. Memory: 48 KiB, once. Risk: none to the guest's bytes by reading (the stored bytes always come from zstd on the unit's bytes at the time it goes); a stale size could only change which slots are left. Gain not measured. PS5 only. |
| `EDEN_CRAM_KEEP_FREE_MIB` | 512 | Free pool the keeper holds; `0`: no keeper |
| `EDEN_CRAM_IDLE` | 1 | `0`: no Idle slots (packing chooses by writes, and no swap) |
| `EDEN_CRAM_RECOVER_PIECES` | 0 | `1`: a recovery takes the whole ask, in any pieces, and goes on to the store when packing falls short; the failed allocation is retried at most three times (`issue #18`) |
| `EDEN_CRAM_SCAN_OFF` | 0 | `1`: stops only the scanner thread's 20 s pass (`ScanPass`); the guest memory service stays on and answers faults |
| `EDEN_CRASH_GUEST_REFUSAL` | 0 | `1`: the crash report (`headless/crash_report.cpp`) adds a `guest write refused:` line between `what:` and `where:` naming the last guest write the service refused (`eden_guest_write_refused`): its address, why (1: it faulted again and again with nothing to change; 2: no block was left for its slot) and its slot state (Zero, Own, Shared, Fine, Packed, Idle, Clean). Read once at `Install`. `0`: the report is as before |
| `EDEN_UP_PACK_REFUSAL_FIT` | 0 | `1`: after a refused allocation, the recovery asks for twice the refused size, rounded up to 2 MiB, with a floor of 8 MiB |
| `EDEN_UP_PACK_SPARE_BLOCKS` | 0 | 0 to 32: 2 MiB spare blocks kept for the packed store at service start, used only after the pool refuses a destination block; the packed slot's source block refills the bank, and service stop gives it back |

Deleting `cache/swap/` while no game runs is always safe: the next session starts an empty store.

### A store that starts full

A store that a session filled stays full when the next session starts: it starts over only when
less than a quarter of its size is left and its day is due, and with `EDEN_SWAP_START_OVER_HOURS=0`
it never does. Until issue #122 such a store took nothing new: every unit that was not found there
was refused by the store's size, and a failed allocation whose recovery needed that room ended the
session (crash `crash-20261214-001244`: 16384 MiB of 16384 held, 0 MiB written, 1386 slots refused
by the store's size).

With `EDEN_SWAP_REUSE=1` the slots an earlier session left and that no page of this session holds
count as free. The session marks a store slot as held when its lookup finds it, and when a unit is
written into it; a page can hold a store slot of this store only after such a lookup. A memo entry
that names a store slot is dropped at the start, because an earlier session made it and a reuse
since may have written over that slot; the unit is looked up again. At the start no slot is held,
so every slot an earlier session left is free. When the store has no room for a new unit, a slot
that only serves content reuse takes it instead of a refusal. Both ways a slot goes out take such a
slot: the
slot's own (`SwapOutSlot`) and the pack's units (`UnitsOut`, the way a recovery gives a slot up).
The first unit that goes into it writes the slot's bytes and hash again, so its old content is no
longer found, and the slots the search does not reach keep theirs for the sessions after. The data
write still comes before the index write.

The store's format does not change: a slot is 64 KiB of `store.bin` and 8 bytes of `index.bin`
before and after. The switch also adds the `EDEN_SWAP_REUSE on` line at start, with the free
slot count. The owner checks the two console runs of acceptance criterion 4; that check has not
run yet.

### What that means for the storage

The store is 16 GiB at most, each of its slots is written once, and it starts over once a day
at most. So the storage takes at most 16 GiB for each time the store starts: 16 GiB a day over
any stretch of days (32 GiB within one day when a store fills up, starts over and fills up
again), 6.3 TB a year for a console that fills it every single day. With `EDEN_SWAP_REUSE=1` a
session writes over the slots an earlier session left, so it writes no more than its budget allows
and the store grows by nothing then; the count of writes is no higher than the sessions that would
otherwise have started the store over. The console's internal drive
is 825 GB to 2 TB of flash, depending on the model. Sony does not publish its endurance;
consumer TLC drives of about 1 TB are commonly rated near 600 TBW, of which that is about 1%
a year.

Measured: Mario Kart World writes nothing in its first five minutes, 2.2 to 2.5 GiB in 30
minutes and about 7 GiB in an hour; Ocarina of Time and Donkey Kong Bananza write nothing. Half
an hour of Mario Kart World every day is about 0.9 TB a year. The store itself takes up to
16 GiB of the storage for good, where the first design's file took 2 GiB at most and only while
a game ran.

## How it is kept safe

- A lookup compares bytes: neither two contents with one hash nor an index that a power cut left
  ahead of its store can pass for a slot's data. A slot of the store counts only when both its
  bytes and its hash are there.
- A slot of the guest's memory is hashed whole when it goes and checked when it comes back
  (Lichii trusts the store there). Data that does not match ends the session with a line in the
  log; it never reaches the game. (24,795 slots were read back in the test runs of the first
  design and 28,430 in those of this store; none failed.)
- A write that fails or is cut short (storage full, an I/O error) leaves the slot as it was, with
  its block, and ends swapping for the session. With `EDEN_SWAP_INDEX_BATCH=1` the index write comes
  after the call's data writes: a failed index write leaves those slots readable from `store.bin` in
  the session, but `index.bin` does not name them, so the next session does not read them. With
  `EDEN_SWAP_DATA_BATCH=1` the call's data write comes first: a failed data write leaves its slots'
  bytes in the service's own buffer, readable for the rest of the session, and `index.bin` does not
  name them. With the switch on, that failure also refuses every later append of the session: their
  bytes would reach `store.bin` with no index entry. With the switch off, a direct write that fails
  refuses only its own append: the next append tries its own write, as it did before the switch.
- No slot of the store is rewritten while a page of the session holds it. Without
  `EDEN_SWAP_REUSE` no slot of the store is rewritten at all; with it, only a slot that an earlier
  session left and that no page of this session holds (the lookup that would make a page hold it has
  not run for it) is written again, so no fault handler reads bytes that are being written. A fault
  handler therefore reads without any lock against the one writer. With
  `EDEN_SWAP_DATA_BATCH=1` a fault handler may read a slot from the service's gather buffer
  instead, before its write. A run of the buffer starts after the slots already in it, so their
  bytes are never written again; and the writer waits for the readers in the buffer before it
  starts a run at the buffer's start. The compare path (`SwapHeld`, which checks a slot the index
  names) copies a pending slot out of the buffer while it holds such a reader count, into a buffer
  of its caller, so the bytes it hands out cannot be written over by the writer's next run or by
  any later call.
- No slot of the guest's memory is ever readable half-written or half-read: it is locked while it
  changes, has no access until its data is complete, and is filled in a mapping of its own before
  it is shown.
- The system never reads guest memory on the app's behalf. A slot that is Idle or in the store has
  no access, and a system call given a pointer into it (a file write, a socket send) would fail
  instead of faulting it back in. The input buffers of the guest's service requests are now always
  copies made by the emulator's own read (`hle_ipc.cpp`), and slots being written are never made
  Idle.
- Without storage access (`/data` not reachable) there is no swap store.
- With `EDEN_SWAP_HOT_COPY=1` the store copies its hot units into a new pair instead of emptying
  itself. The copy writes `store.copy`, `index.copy` and `last-hit.copy`, syncs them, and renames
  each over its old file (index and markers first, store last). A copy that fails before the first
  rename leaves the old pair as it was, and the report names the step that failed. A copy that
  fails after it ends swapping for the session. A missing, malformed or future `started` starts
  nothing. The copy runs inside `SwapStart`, so a first start on the frame path would make a frame
  wait for it. That is not checked yet.
- With `EDEN_SWAP_COPY_REPORT=1` the launch copy's line adds `copy_bytes`, the copied units in
  bytes (`copied` times 64 KiB), and `copy_ms`, the time of the whole copy in ms, syncs included.
- With `EDEN_SWAP_HIT_REPORT=1` the `EDEN_SWAP now` line adds `hash_hit_pct`, the units found in the
  store as a share of the units hashed since the store started (in percent, floored; `0` before the
  first hash), and `store_growth_mib`, the units the store holds above those it held at the start,
  in MiB. Compare a rotated store with a warm one on these two numbers.
- The bound on the writes is only as good as the time in `started`. It is written, and synced,
  before the store is emptied; a store whose time cannot be written does not start over; and a
  time from after now (a console that lost its clock, or had it ahead) is left as it is and
  waited for, since a clock that is wrong at every other launch would otherwise empty the store
  at every other launch. Deleting `cache/swap/` is the way out of a time far ahead.
- What the storage has free is asked once a scanner pass. When that cannot be told (the folder
  was deleted under a running game, say), the store does not grow.

## Mario Kart World: two causes

On `main` Mario Kart World ended early on every try (48 s after launch in this set's run, and
in all 6 runs of another series the day before). Two things were behind that, and swap is the
answer to the second one only.

### The render resolution, changing every frame

Mario Kart World chooses its render resolution frame by frame, from how long the GPU took for
the last frames. That is what filled the pool, and swap cannot fix it: it fed it.

What happened, measured with `EDEN_NX2_TC_SHAPES=1` and `EDEN_NX2_MEM_TRACE=1`:

1. A frame comes late. Any cause will do: a request for memory that packs slots while the frame
   waits, slots read back from the storage, the game streaming the next part of a track.
2. The game lowers its render resolution, then changes it again every frame: 1616x900, 1604x900,
   1608x904, and so on. Every size needs its own set of render targets, at new addresses.
3. The texture cache makes them: 25,000 to 28,000 images in 600 frames instead of 1,000 to 5,000,
   in 3,000 to 4,000 different shapes. GPU-written images go from 0.48 GB to 1.2-2.2 GB, the
   driver's memory from 4.5 GB to 6-7.6 GB, within seconds.
4. The pool runs out. Allocations wait for memory, frames take 60 to 120 ms with single frames of
   1 to 5 s, the resolution keeps changing, and the state holds itself up until something fails.

It started in three places: at the main menu (the world is drawn behind it), in the first seconds
of a race, and about 70 s into a race, when the next part of the track streams in.

The fix is the GPU clock, a setting the core already has: how much shorter the GPU's time for a
frame looks to the game. With boost (the core's default) it looks 4 times shorter, with overclock
16 times. The port adds a third step, fixed: 256 times (`gpu_clock_divisor`,
`headless/performance.h`, read in `GPU::GetTicks`).

| Mario Kart World, PS5 Pro, GPU clock | Runs | Ended early |
|---|---|---|
| boost, `main` | 1 (and 6 the day before) | all (this one after 48 s) |
| boost, with swap (the first design's variants while it was made), 5 minutes | 21 | 13; 3 more ran at 12 to 22 FPS |
| overclock, with swap, 5 minutes | 9 | 0 |
| overclock, with swap, 10 to 30 minutes | 7 | 6, after 8 to 17 minutes |
| fixed, with swap, 30 minutes or more | 17 | 6, none of them this way (see [Results](#results)) |
| fixed, no swap, 5 minutes | 2 | 0 |
| fixed, no swap, 30 minutes | 1 | 1, after 10 minutes (the pool ran out, see below) |

Overclock holds the resolution through frames of up to about 270 ms. That is enough for a race.
In a session a longer frame comes sooner or later: a request for a 128 MiB staging buffer that
waited 300 ms for memory set the loop off 9 and 14 minutes into two sessions, and both ended
within the minute. With fixed, frames of 1 to 12 s (allocations waiting for memory late in a
session) did not: the cache made at most 8,914 images in 600 frames.

Mario Kart World gets fixed unless the settings file says otherwise
(`"performance": { "gpu_clock": "normal" | "boost" | "overclock" | "fixed" }`, for every game or
under `"games"` for one; `EDEN_GPU_CLOCK` in `env.txt` goes before both). Other games keep boost.
The game then renders at its full resolution all the time. On a PS5 Pro that costs nothing that
could be measured: the 5-minute runs with overclock (33.3 to 35.9 FPS) and with fixed (34.4 to
35.5) are in the same range.

### A session that needs more than the pool has

With the GPU clock fixed and no swap, Mario Kart World runs its first races: 2 of 2
five-minute runs at 34 FPS, with no allocation refused at all. The pool is still too small for a
session. Each track brings its own textures, among them arrays the emulator has to decode (one
of 1434x1434 with 46 layers takes 560 MiB of graphics memory), and what the game holds grows
with every race. Ten and a half minutes into the session without swap an allocation found the
pool empty (4 MiB free of 13,440), 99 of 118 requests for memory had come back with nothing,
and the session ended. With swap the same session runs its 30 minutes; see
[Results](#results).

## What else changed, and why

Testing swap showed faults that are not about swap itself. Each ended a Mario Kart World
session on its own.

1. **Memory asked back was counted but not given back.** A recovery told the driver "32 MiB back"
   while the blocks had gone to refill the service's own stock for unpacking. The driver's second
   try found nothing. A recovery now gives blocks straight to the pool and counts only those.
2. **One retry.** The driver asked for memory back once and tried once more. By then another taker
   often had it. Buffers and images are now tried again for up to 2 s after asking memory back
   (`RetryAfterRecovery`, `vulkan_memory_allocator.cpp`), the heap for up to 2 s, and a guest
   write that waits for a block asks for one itself instead of only waiting for the caches.
3. **A mapping taken away under its writer.** The heap gave memory back with `munmap`, then reserved
   the range again. In between, a mapping another thread asked for without a fixed address could
   land there, and the reservation then removed it. The guest memory service unpacks and zeroes
   blocks through such mappings, inside fault handlers. A fault there ends the app with no crash
   report: this was the "silent exit" at Mario Kart World's second race load. Ranges are now
   reserved in one call over the mapping (`ReserveOver`), and the service's views have address space
   of their own (`MapView`).
4. **The game's working memory was packed.** A recovery took slots unwritten for 10 s. Unwritten is
   not unread: the game's threads faulted them back in at once (20,000 unpacks in two minutes) and
   frames took three times as long. A recovery now takes only Idle slots.
5. **Memory was asked back by the thread that draws.** Each request packed or wrote slots while a
   frame waited. A keeper thread now looks at the pool five times a second and frees what costs no
   write before an allocation has to ask.
6. **A block in one piece, asked of 2 MiB blocks.** The heap wanted an 88 MiB block in one piece
   when the next part of a track streamed in. The pool had none, and guest memory was packed and
   written to the storage twenty times over while the thread waited, although no amount of 2 MiB
   blocks makes one 88 MiB block. The heap now takes such a block in pieces at once.
7. **The packed store kept its blocks.** A block of the packed store went back only when all of its
   data had. Ten minutes into a session the store held 544 MiB of blocks for 282 MiB of data. Data
   in blocks less than half full now moves together (`StoreCompact`).
8. **A taker that did not ask.** The emulator's sparse tables (the GPU's page tables among them)
   and the guest's memory when it is handed out take their 2 MiB pieces in `CommitSparsePage`,
   which ended the app at the first refusal. 21 minutes into a session a piece of the GPU's page
   tables found 1 MiB free, with 1 GB of Idle slots and most of the swap budget unused (1 of the 4
   thirty-minute sessions run after the keeper stopped writing to the storage; while it wrote, it
   kept more of the pool free). The commit now asks for memory back and is tried again for up to 2 s
   (`CommitWithRecovery`, `memory_pages.cpp`; `EDEN_SPARSE_COMMIT_TEST=N` refuses the first try
   of every N-th commit, to test that path: with 20, a 5-minute session ran at 35.0 FPS and each
   refused commit had its memory at the next try). No session has ended that way since.
9. **Tries that were gone in 20 ms.** A graphics allocation that found no memory asked for some
   back and tried again, 40 times, and waited 50 ms before the next try only when nothing had
   come back. 41 minutes into a session each request brought 2 MiB (what the try before it had
   left behind), 32 tries were used up in 20 ms and the other 8 in 0.4 s, and a render target
   went without memory, at a load where the images before it had theirs after up to 18 tries.
   The tries now go by the clock: for 4 s, with a wait after every try that failed
   (`RetryAfterRecovery`, `vulkan_memory_allocator.cpp`), or until 8 requests in a row brought
   all they asked for.
10. **A render target without memory ended the session.** The texture cache leaves an image
    that got no memory out and makes it again later, but handed the framebuffer the null view
    for it, and the driver read through a null handle (the invalid access that ended two of the
    sessions in the tables below, a second after `No memory for the 1920x1076x1 image`). The
    target is now left out of that draw, as upstream Eglantine does since its #1766 (`043c2ce162`).

## Results

A PS5 Pro (the pool is 13,440 MiB) unless said otherwise, release builds with scripted input.
Mario Kart World at 1x: from the title into a Grand Prix, race after race; the first race starts
about two minutes after launch. FPS and frames over 100 ms are counted from 2:30 on. "Written"
is what went to the storage in the session, "found" what went to the store without a write.

### Mario Kart World, 5 minutes

| | Runs | Ended early | FPS | Frames over 100 ms | Written |
|---|---|---|---|---|---|
| `main` | 1 (and 6 the day before) | all (this one after 48 s) | | | |
| the store, empty | 1 | 0 | 33.7 (while 1 GiB was read from the console over FTP) | 0 | 0 |
| the store, after two 30-minute sessions | 1 | 0 | 34.1 | 0 | 0 |
| the store with Lichii's pass (`EDEN_SWAP_PASS=2`), empty | 1 | 0 | 35.2 | 1 | 648 MiB |
| the first design | 6 | 0 | 34.4 to 35.5 | 0 to 1 | 0 |
| `EDEN_SWAP=0` | 2 | 0 | 34.1 to 34.2 | 0 to 1 | 0 |

No allocation was refused in any of these: the first races fit once the render resolution
holds still, and nothing has to be written. Only Lichii's pass writes, ahead of a need that
does not come.

### Mario Kart World, 30 minutes

The store:

| | Store at launch | Outcome | FPS | Frames over 100 ms | Worst frame | Written | Found | Slots written | Dropped by a later write |
|---|---|---|---|---|---|---|---|---|---|
| on request, 1 GiB and 8 GiB an hour, 1st session | empty | ran | 31.5 | 117 | 3.8 s | 2,468 MiB | 486 MiB | 1,300 | 629 (48%) |
| the same, 2nd session | 2,468 MiB | ran | 31.0 | 112 | 5.8 s | 2,229 MiB | 1,236 MiB | 1,233 | 668 (54%) |
| the same on another store, 2nd session | 1,743 MiB | ran | 31.2 | 121 | 4.5 s | 2,152 MiB | 985 MiB | 1,193 | 613 (51%) |
| on request with Lichii's budget, 1st session | empty | ended at 29:48 (out of device memory) | 31.5 | 107 | 3.8 s | 1,717 MiB | 448 MiB | 924 | 521 (56%) |
| Lichii's pass and budget, 2nd session | 654 MiB | ended at 22:15 (a render target without memory) | 30.1 | 100 | 6.1 s | 1,924 MiB | 865 MiB | 1,003 | 775 (77%) |
| Lichii's pass and budget, 3rd session | 2,610 MiB | ended at 29:17 (out of device memory) | 29.6 | 173 | 10.1 s | 2,409 MiB | 1,460 MiB | 1,356 | 1,045 (77%) |

With slots going on request and the budget at 1 GiB and 8 GiB an hour, 3 of 3 sessions ran
their 30 minutes, at 31.0 to 31.5 FPS with 2.2 to 2.5 GiB written (the first design, in the
last two rows of the table below: 30.5 to 31.2 FPS and 2.3 to 2.8 GiB), and so did the first
half hours of the sessions under "an hour" below. A second session found a third of what it
sent in the store already (36% and 31%; a first session finds 16%, what it sent before itself)
and wrote as much as a first one all the same: what the store saves this game is within the
spread between sessions.

The sessions with Lichii's budget or pass ended for want of memory at a load. With the pass the
budget was spent ahead of need: 77% of the slots written were dropped by a later write of the
game's, where it is about half when slots go on request.

The first design (a file per session), for comparison:

| | Outcome | FPS | Frames over 100 ms | Worst frame | Written | Slots written | Dropped by a later write |
|---|---|---|---|---|---|---|---|
| `EDEN_SWAP=0` | ended at 10:29 (out of device memory) | 30.7 | 21 | 12.6 s | 0 | | |
| the keeper writes, copies ahead (as first built) | ran | 30.8 | 116 | 11.1 s | 3,429 MiB | 2,139 | 1,594 (75%) |
| + the count of reuse, last resort | ran | 30.9 | 111 | 7.5 s | 3,762 MiB | 2,326 | 1,630 (70%) |
| on request only, no copies | ran | 30.7 | 116 | 5.0 s | 2,757 MiB | 1,705 | 948 (56%) |
| + only what the pool lacks, 3 runs | 2 ran; 1 ended at 21:14 (a table's commit, see above) | 30.5, 31.2 | 129, 124 | 4.2 s, 4.8 s | 2,287 and 2,765 MiB | 1,414, 1,717 | 546 (39%), 896 (52%) |
| + commits that ask, 2 runs | ran | 30.6, 30.8 | 148, 128 | 5.7 s, 5.2 s | 2,728 and 2,490 MiB | 1,681, 1,533 | 864 (51%), 708 (46%) |

A long session of this game needs more than the pool holds: at the end of the sessions that
ran, 1.0 to 1.5 GB of its memory had their bytes on the storage only. Most of what it can give
up is memory it reuses, which is why about half of the slots are dropped by the game's own next
write however they are chosen. What the choices changed is how much is written for the same 30
minutes; the frame rate is the same in all of them. Writing on request only is what made the
difference, in the first design and again with the store.

What is written goes at a few loads. In the first session of the first table, 722 MiB had been
written after 21 minutes; 800 MiB went within the next minute and 730 MiB in the session's last
one, each time for a track's textures (the 560 MiB array and a 128 MiB staging buffer among
them), which found the pool empty and nothing left to take but memory the game reuses (826
slots as a last resort, two thirds of the slots written). At the first of those loads 30
requests in a row found no slot left to take at all. `EDEN_SWAP_LAST_RESORT=0` leaves such
requests empty-handed from the start; some allocations can do without (an image is not made),
others end the session, as the run without swap shows.

### Mario Kart World, an hour

Each from an empty store. (The 30-minute sessions above were run before items 9 and 10 above
and before a slot's new units went in one write; so was everything in the sections below but
the runs without PS5 Pro memory, which are of the code as it is.)

| | Outcome | FPS | Frames over 100 ms | Worst frame | Written | Found | Time in writes |
|---|---|---|---|---|---|---|---|
| before items 9 and 10 above | ended at 41:28 (a render target without memory) | 30.4 | 202 | 5.2 s | 4,104 MiB | 1,463 MiB | 19 s at 40:40 |
| with them, and a write for each run of a slot's new units | ran | 28.4 | 377 | 29.1 s | 6,934 MiB | 3,376 MiB | 199 s |
| as it is now: one write for a slot's new units | ended at 53 minutes (a GPU protection fault) | 29.9 | 268 | 6.0 s | 5,500 MiB | 2,387 MiB | 44 s |

The last two, by ten minutes (a write for each run / one write):

| Minutes | FPS | Worst frame | Written by then | Speed of the writes |
|---|---|---|---|---|
| 2 to 12 | 31.6 / 31.0 | 1.7 s / 2.5 s | 0.4 / 0.4 GiB | 196 / 161 MiB a second |
| 12 to 22 | 30.8 / 30.6 | 2.4 s / 4.1 s | 1.1 / 1.5 GiB | 190 / 185 |
| 22 to 32 | 29.4 / 29.2 | 4.8 s / 3.5 s | 3.0 / 2.8 GiB | 146 / 190 |
| 32 to 42 | 27.3 / 29.9 | 6.7 s / 6.0 s | 4.0 / 4.1 GiB | 41 / 157 |
| 42 to 52 | 27.3 / 28.7 | 29.1 s / 5.9 s | 5.8 / 5.4 GiB | 27 / 66 |
| 52 to 60 | 23.0 / (ended) | 13.7 s | 6.8 GiB | 11 |

The second half of an hour costs more than the first. What the game holds grows with every
race, each load takes more from memory the game itself reuses (86% of the slots written in the
hour were dropped by a later write of the game's), and more than half of what an hour writes
is written in its second half. An hour is about 7 GiB: the store's 8 GiB are little more than
an hour of this game, after which its long sessions end early again until the store starts over
the next day.

One write for a slot's new units is what keeps that second half playable. Late in a session the
store has most units of a slot and the new ones lie scattered among them; each run of them was a
write of its own, and a write costs about 5 ms on this storage whatever its size. In the last
eight minutes of the hour that ran, 971 MiB took 85 s to write, and its second half had frames
of 9 to 29 s while loads waited for writes. With one write a slot that part of a session is
written at 66 to 157 MiB a second, and no frame took longer than 6 s.

The session that ended at 53 minutes did so with a GPU protection fault: the GPU read a page in
the driver's 32-bit window (descriptor sets, shader code) that was not mapped, and the system
ended the app. No allocation had been refused in the minute before. It is the only such fault
in the runs kept, and its cause is not found. A session of this game close to an hour is at the
edge of what the pool holds in its 2 MiB pieces; what moves that edge is less graphics memory
for the game (see [What could lower the writes further](#what-could-lower-the-writes-further)),
not more swap.

### The Legend of Zelda: Ocarina of Time

| | Runs | FPS | Frames over 100 ms | Written |
|---|---|---|---|---|
| the store, 3 minutes | 3 | 33.2 to 33.4 | 0 | 0 |
| the store with Lichii's pass, 1st and 2nd session | 2 | 33.5, 33.3 | 0 | 501 and 497 MiB (480 MiB found by the 2nd) |
| the first design, 3 minutes | 6 | 33.5 to 34.2 | 0 | 0 |

The pool gets short (its largest free block goes down to 1.0 GB, and 3.0 GB of the game's memory
sit Idle), no allocation is refused, and nothing is written. `main` ran the same scene at 33.2
and 33.7 FPS (2 runs; by the game's frames, which gives 33.5 for the store's runs and 33.6 to
34.2 for the first design's six). With its pipeline cache removed (the game's own squeeze used
to be the heap while pipelines compile at the scene's load) it was the same with the first
design: 33.4 and 33.8 FPS, 33.1 on `main`, the pool's largest free block never under 0.8 GB,
nothing written. In none of these runs did Ocarina of Time need swap.

### Donkey Kong Bananza

Two 3-minute runs with the store: 30.6 and 30.1 FPS (the first design: 30.5, `main`: 30.2). The
pool never gets short (its largest free block stays above 6 GB), so the store is not even
opened.

### Without PS5 Pro memory

The same console with the app's memory mode of a PS5 (12,224 MiB: `attribute3` `0x80040` in
`param.json`).

| | Runs | Outcome | FPS | Frames over 100 ms | Worst frame | Written |
|---|---|---|---|---|---|---|
| Mario Kart World, 5 minutes, the store (1st and 2nd session) | 2 | ran | 33.7, 34.0 | 13, 6 | 0.98 s, 0.29 s | 597 and 297 MiB (12 and 216 MiB found) |
| Mario Kart World, 30 minutes asked for, the store | 1 | ended at 10:40 | 30.0 | 68 | 12.4 s | 2,255 MiB |
| Ocarina of Time, 3 minutes, the store | 1 | ran | 33.3 | 0 | 0.07 s | 0 |
| Mario Kart World, 5 minutes, the first design | 2 | ran | 33.8 to 34.9 | 6 to 8 | 0.39 s | 433 and 479 MiB |
| Ocarina of Time, 3 minutes, the first design | 1 | ran | 33.7 | 0 | 0.06 s | 0 |

With 1.2 GB less, Mario Kart World's first race needs the store, and its second session finds
there what the first one wrote: half the writes for the same five minutes. (On 2026-11-07 a
build of that day ended 4 of 4 times in this mode, 80 to 154 s into the session.)

A longer session does not fit the budget in this mode. It had written 2.3 GiB after ten and a
half minutes, the budget was used up (4,781 slots refused), a 128 MiB staging buffer found 28
MiB free, and a read of the guest's memory that could get no block for its slot ended the
session. `EDEN_SWAP_BURST_MIB` and `EDEN_SWAP_RATE_MIB_HOUR` buy it minutes at that price, 13
GiB an hour, and the store's 16 GiB would be full after about seventy of them: on a PS5 without Pro
memory Mario Kart World stays a game of short sessions until it needs less memory.

### A store that fills up, and a game started again

With the store limited to 256 MiB (`EDEN_SWAP_MIB=256`) and Lichii's pass, so that it fills
within minutes: the first session wrote 255 MiB and then left 43 slots where they were
(`full=43`). A second session the same day found 102 MiB of what it sent there and wrote
nothing. With `started` set 25 hours back, the third said `(it was full and starts over)` and
wrote 255 MiB again. All three ran their five minutes, at 33.5 to 34.8 FPS: nothing needs the
store that early. A session that needs it and finds it full ends at its next large need, as the
session with Lichii's budget did.

A game left with Touchpad + L1 and started again from the launcher, in the same process (with
Lichii's pass again, for writes in both): the first had written 1,102 MiB when it was left, with
418 MiB of its memory in the store. The second found 269 MiB of what it sent there already,
wrote 871 MiB, and had 295 slots read back, all as they went.

### What the tests wrote to this console

About 96 GiB in two days: 58.6 GiB by the first design's runs (its ledger's `written_ever`
after the last of them), most of it by the variants that wrote ahead of need, and about 37 GiB
by the store's (30 runs, 9 of them sessions of 22 minutes to an hour). The test stores are
deleted.

## What was tried and dropped

- **A file per session, with a ledger** (this branch's first design). Slots went to
  `guest-memory.swap` in the cache folder, unlinked while open and 2 GiB at most, compressed with
  LZ4 where that saved a tenth. A ledger beside it counted what the session, the day and the
  console's life had written (4 GiB a session and 8 GiB a day at most). It ran Mario Kart
  World's 30 minutes, with the numbers above. It wrote about as much in such a session as the
  store does (2.3 to 2.8 GiB, the store 2.2 to 2.5), so that is not what it was replaced for.
  The store keeps what it holds for later sessions (a game whose memory is the same every time
  writes it once), sends only the 64 KiB units of a slot that changed, and bounds the writes
  by its size where the ledger counted them.
- **Lichii's pass as the default**, and **Lichii's budget**: both under [The store](#the-store),
  with the sessions that ended early in the table above.
- **A store that starts over whenever it is full.** Mario Kart World fills 16 GiB in a couple of
  hours of play, so a day of it would have written the store several times over. Once a day
  bounds what the storage takes; the price is that Mario Kart World's long sessions end early
  for the rest of a day in which the store has been filled.
- **Writing ahead of need** in the first design (slots idle for 30 s went to the file while the
  pool had less than 3 GiB free). The race then started with the room it needs. But 1 GB had
  gone to the file, and the game wanted 800 MiB of it back within seconds when it streamed the
  next part of the track. 3 of 3 runs ended worse than without it, with 2.0 to 2.3 GiB written
  each. Lichii's pass, tried on the store later, is the same idea and went the same way.
- **Taking slots that are only unwritten** when the idle ones run out. It fed the state described
  under Mario Kart World instead of ending it: 0.7 to 2.0 GiB written per run for nothing.
- **The keeper writing** to hold 512 MiB free at all times. In a 30-minute Mario Kart World
  session it had most of 3 GiB written, two thirds of it for slots the game wrote over within
  minutes, while requests after a failed allocation came 42 times. Free memory also draws
  takers: the graphics caches keep more when the pool has more. (`EDEN_SWAP_KEEPER=1` still
  does it.)
- **Copies made ahead** for slots that are read and not written (while the slot stays, so that a
  busy moment can take it for nothing). 248 of 280 copies were dropped by a write: early in a
  session nothing tells memory the game keeps from memory it has not reused yet.
- **Letting reused memory go after 2, 4, 8, then 16 minutes unwritten.** Of the slots written
  after one and two such counts, 74% and 83% were dropped by the game's next write.

## What could lower the writes further

- **The texture array.** The largest single need is a decoded texture array per track:
  1434x1434, 46 layers, 560 MiB as RGBA8, asked for in one piece. Late in a session most of
  what is written is written to make room for it and for its 128 MiB staging buffer (in the
  2nd session on another store above, 729 MiB went to the store within the 30 s of one such
  load, and then seven smaller requests found no slot left to take). Keeping that array
  compressed for the GPU is a change to the texture cache, not to swap, and would save more
  than anything left in the swap policy. (Upstream Eglantine backs Mario Kart World's oversized
  lightmaps at lower detail since its #2459; whether that is this array was not looked into.)
- **Lichii's memory step.** There a unit stays in memory when zstd (level 1) brings it to 48 of
  its 64 KiB or less, and goes to the store otherwise. Here a slot stays in memory when LZ4
  brings all of its 2 MiB to 60% or less. Measured on what Mario Kart World had the store hold
  (1 GiB of a 3.9 GiB store, in four parts): zstd would have kept 36% of the units in memory
  (27% to 48% by part) at about half their size, LZ4 with the same limit 29%. For the same
  memory given back that is about a fifth fewer bytes written with zstd, a sixth with LZ4. The
  price: a quarter more slots have to be taken for the same memory, at the loads where there
  are no more slots to take as it is, and a slot then comes back from two places. Not done.

## Reading the log

`EDEN_SWAP on: /data/eglantineps5/cache/swap holds 4698MiB from earlier sessions, may hold
8192MiB; burst=1024MiB rate=8192MiB/h` is printed when the pool first gets short and the store
is opened. `(it was full and starts over)` after the size says that this launch emptied it.

A crash report has a line for it: `swap: on, the store holds 8100 MiB of 8192, 2152 MiB written
this session, 17 slots refused by the budget and 3 by the store's size`. A session that ended
for want of memory with slots refused is one that a larger budget (`EDEN_SWAP_BURST_MIB`,
`EDEN_SWAP_RATE_MIB_HOUR`) or a store with room would have carried further.

`EDEN_SWAP now on=1 (ok) store=5500MiB out=900MiB clean=36MiB written=5500MiB found=2387MiB
zeroes=70MiB write_ms=43819 writes=3112 reused=1546 dirtied=3428 reads=5017 read_avg_us=2928
read_max_us=84831 denied_rate=0 full=0 absent=8269 idle_now=1934MiB idled=120550 woken=96306
kept_free=18822MiB/9901 last_resort=2534 late_reads=0/0`

- `store`: what the store holds, earlier sessions' slots included.
- `out`: guest memory whose only copy is in the store now. `clean`: resident, with its bytes
  there too.
- `written`: what this session added to the store, which is what the storage took.
- `found`, `zeroes`: what went without a write, the store holding it already or it being zeroes.
- `write_ms`, `writes`: time spent in those writes, and how many they were (one for a slot's new
  units). `reads`, `read_avg_us`, `read_max_us`: slots read back.
- `reused`: Clean slots that gave their block up again with neither a lookup nor a write.
- `dirtied`: slots a write of the game's took out of the store's keeping.
- `denied_rate`, `full`: slots that stayed because the budget or the store's size said no.
- `absent`: slots that could have gone without a write and were not all there.
- `idle_now`, `idled`, `woken`: Idle slots now, made, and touched again.
- `kept_free`: what the keeper freed before any allocation failed, and in how many passes.
- `last_resort`: slots the game reuses that went because a request had nothing else.
- `late_reads`: read faults that found their slot back already, and those that faulted again.

With `EDEN_NX2_PORT_PERF_COMMON=1`, a game whose **Swap file** is off adds one line of its own
after the `EDEN_SWAP` line: `EDEN_SWAP_SESSION off=1 reason=Swap file`. The `EDEN_SWAP` line
itself keeps exactly the fields above.

`EDEN_SWAP_TIMERS=1` adds one `EDEN_SWAP_TIME now` line after each `EDEN_SWAP now` line. It splits
the swap's work into four timed stages and counts why each keeper call ended:

```
EDEN_SWAP_TIME now data_write_ms=43000 data_writes=3112 index_write_ms=819 index_writes=3112 compress_hash_ms=2100 compress_hashes=49792 compare_read_ms=2600 compare_reads=5017 total_ms=48519 end_target=40 end_budget=2 end_waiter=1 end_room=0 end_none_idle=5 pack_wait_max_us=412000 end_yield=0 hash_ms=1900 hashes=49792 data_slots=99704 data_slots_failed=0 memo_compress_skips=0 memo_hash_skips=0 memo_find_skips=0 memo_stale=0
```

- `data_write_ms`, `data_writes`: the time and the count of the writes of slot bytes to `store.bin`.
- `data_slots`: the store slots (64 KiB each) carried by those data writes. `data_write_ms` divided
  by `data_slots` is the data write time per slot; `EDEN_SWAP_DATA_BATCH=1` lowers it by putting
  several slots that land side by side in one write.
- `data_slots_failed`: the store slots a failed data write did not carry to `store.bin`. They stay
  readable in the service's buffer for the session, and `index.bin` does not name them. This count
  keeps them out of the per-slot time, which only `data_slots` divides.
- `index_write_ms`, `index_writes`: the time and the count of the writes of hashes to `index.bin`:
  one for each slot appended, or one for each call that appends slots with
  `EDEN_SWAP_INDEX_BATCH=1`. `write_ms` above stays the sum of these two.
- `compress_hash_ms`, `compress_hashes`: the time and the count of zstd on a unit and of its hash.
- `compare_read_ms`, `compare_reads`: the time of the storage reads that compare a unit with a slot
  the index names, and the count of the reads that returned data. The service keeps the count
  whether or not the timers are on; the line prints it only with `EDEN_SWAP_TIMERS=1`.
- `total_ms`: the sum of the four stages above. `pack_wait_max_us` is reported on its own and is
  not part of it.
- `end_target`: keeper calls that freed what they asked for.
- `end_budget`: keeper calls that stopped because the burst budget was spent.
- `end_waiter`: keeper calls that found another thread holding `pack_mutex`, plus keeper calls that
  gave the lock up between two slots (`EDEN_SWAP_KEEPER_YIELD=1`). `end_yield` counts the latter.
- `hash_ms` and `hashes`: the hash's share of `compress_hash_ms` and `compress_hashes`. The rest of
  that stage is Zstd.
- `resolve_hits` and `resolve_absent`: with `EDEN_SWAP_HASH_RESOLVE=1`, the units the index named
  (at most one compare read each) and the units it did not (no compare read). Both are `0` with the
  switch off. `compare_reads` falls only where the index names one hash for more than one slot: in
  a store where no two slots share a hash, each match costs its one read either way. That is the
  switch's whole gain, and it is also its price: the switched path reads only the first slot the
  hash names, so a unit whose bytes equal a later slot that shares the hash is appended again
  rather than reused. The off path reads up to eight of those slots and reuses the match. The
  switch is therefore useful only with a store whose index names one hash for several slots; a
  console measurement to confirm such a share in T1 is still open.
- `memo_compress_skips`, `memo_hash_skips`, `memo_find_skips`: zstd calls, hashes, and store
  lookups (each with its compare read) that `EDEN_SWAP_MEMO=1` did not repeat. All 0 with the switch
  at `0` or `2`.
- `memo_stale`: units whose memo did not agree with their bytes. `EDEN_SWAP_MEMO=2` compares every
  unit that has a memo. `EDEN_SWAP_MEMO=1` sees only a unit of zeroes that has a memo. It must be 0.
- `recover_deadline_cuts`: requests that held `pack_mutex` and took no further slot because the
  time of `EDEN_RECOVER_DEADLINE_MS` was up. Counted with or without `EDEN_SWAP_TIMERS`.
- `recover_lock_cuts`: requests whose time was up while they waited for `pack_mutex`. They got the
  idle blocks only.
- `recover_try_timeouts`: requests that never wait without end (the heap, a fault handler) and did
  not get `pack_mutex` in their half second. This count does not depend on a switch.
- `end_room`: keeper calls that stopped because the store had no room.
- `end_none_idle`: keeper calls that found no Idle slot to take.
- `pack_wait_max_us`: the longest wait for `pack_mutex` seen by a thread that is not the keeper.
- `pack_hold_max_us`: the longest time `pack_mutex` was held by a keeper call or a recovery call:
  from the lock to its release, over the whole call. A hold of several seconds shows how long one
  slot's work keeps another thread out (`issue #25`).
- `pack_hold_p99_us`: an upper bound of the 99th percentile of those holds, in µs. The holds are
  counted in buckets of 1, 2, 4, 8, 16, 32, 64, 128, 256, 512 and 1024 ms, and all longer ones in
  the last bucket. The line prints the bucket's upper edge, or `pack_hold_max_us` when that is
  smaller. It is never more than `pack_hold_max_us`.
- `plan_slots`, `plan_hit_units`, `plan_new_units`: with `EDEN_SWAP_PLAN=1`, the write plans the
  pure planner made, and the units they placed from the store and as new. All three are `0` with
  the switch off.
- `hash_bytes`, `found_bytes`, `append_bytes`, `zero_bytes`: the bytes of the units the store path
  decided, in all, since the store started. Each unit is found in the store, appended, or zeroes, and
  `hash_bytes` is the sum: `hash_bytes = found_bytes + append_bytes + zero_bytes` on every line. The
  four are read together under `pack_mutex`.
- `fsyncs`, `write_calls`: the fsync calls and the write calls of the store's files since the last
  line. A write call is one whole write of a slot's bytes, an index entry or a marker. The store
  calls no fsync of its data or index, so `fsyncs` counts only the markers' flushes.
- `frame_pack_wait_ms`, `frame_fault_read_ms`, `frame_alloc_wait_ms`: the longest wait since the last
  line of a frame thread for `pack_mutex`, of a read back from the store, and of a request for memory.
  The line resets all three.
- `denied_rate`: burst refusals per second since the last line, floored. (`denied_rate` on the
  `EDEN_SWAP now` line stays a count since the start.) `denied_bytes`: the bytes those refusals
  asked for. `denied_wait_ms`: the time from a refusal to the next grant, in ms. A refusal still open
  at the line counts up to it.
- `end_yield`: keeper calls that ended because a thread wanted `pack_mutex` and the keeper gave the
  lock up between two slots (`EDEN_SWAP_KEEPER_YIELD=1`). It is included in `end_waiter`.
- `second_hash_skips`: units that matched a slot verified this session on both hashes, so they caused
  no compare read (`EDEN_SWAP_SECOND_HASH=1`). `0` with the switch off.
- `hit_victims`, `cold_victims`: slots the pack pass packed in the interval whose bytes the store held
  (no data write) and slots that needed one (`EDEN_SWAP_VICTIM` orders the pass; the counts come with
  it off too). The unit-map pair below follows them.
- `unit_map_reused`, `unit_map_written`, `unit_map_on`, `unit_map_stale`: with `EDEN_SWAP_UNIT_MAP=1`,
  the units the pack took from the per-unit map with no zstd, no hash, no compare read and no data
  write, the units a guest wrote, which the pack worked them out as before, the switch's state (`1`
  when the map ran, `0` when it did not), and the places the map dropped because the store no
  longer held them, which the pack worked out again. The three counts are session-monotonic, like
  the byte counters: nothing on the line resets them. With the switch off all three counts are
  `0`, and `unit_map_on` is `0` too: each field is present, with value `0`, not absent. A pair of
  pulled logs is told apart by `unit_map_on` alone. They are the last fields of the line, in that
  order.

`tools/check-swap-time.py` reads a pulled `stderr.log` and exits non-zero when a `EDEN_SWAP now`
line has no `EDEN_SWAP_TIME` line, when a field is missing or malformed, when the four stages
differ from `total_ms` by more than 5%, when only some of the four memo fields, of the three recover
fields, of the two pack fields, of the two hold fields, of the three plan fields, or of the four
unit-map fields are there, when a unit-map count is not `0` while `unit_map_on` is `0`, when
`memo_stale` is not 0, or when `memo_pack_late` is more than `memo_pack_defers` or `pack_hold_p99_us`
is more than `pack_hold_max_us`. It also fails when `hash_bytes` is not `found_bytes` + `append_bytes`
+ `zero_bytes`, or when one of those four byte counters, or one of the three unit-map counts, is
less than on the line before. With
the two switches above it also fails when only one of `copy_bytes` and `copy_ms` is there, when
`copy_bytes` is not `copied` units of 64 KiB, when only one of `hash_hit_pct` and
`store_growth_mib` is there, or when `hash_hit_pct` is more than 100.

### The memo (`EDEN_SWAP_MEMO`)

A slot that goes in units is given to `UnitsOut`: each unit goes to zstd, a unit zstd cannot pack is
hashed, and its hash is looked up in the store with a compare read. Three cases do that work again
on the same bytes:

- A request's step 0 looks at an Idle slot without writes and leaves it. Step 1 of the same request
  looks at it again with writes.
- The budget, the store's room, or the pool (no block for a slab or for the packed store) refuses
  the slot. The slot stays Idle, and each later request or keeper call looks at it again.
- A unit that stays in a slab when its slot goes in units is looked at again by each sweep
  (`UnitsEvict`) until it goes.

The memo keeps three facts for each unit: zstd could not pack it, its hash, and the store slot that
holds its bytes. A fact is used only while the unit cannot have been written:

| What could write the unit | Why the memo is not used after it |
|---|---|
| A guest or host access to an Idle slot (`WakeIdle`, `MakeDirty`, `ServiceCommit`) | The slot leaves Idle through `UnlockSlot`, which forgets the memo for every state but Idle and Packed |
| The slot goes back to the zero block (`ReturnSlot`: cleared, freed, the range ends) | `ForgetPacked`, `UnitForget`, and `UnlockSlot` forget it |
| A slot is written while Own or Clean, then made Idle again | It had no memo while Own or Clean, and `MakeIdle` forgets once more |
| A touch of a unit of a slot in units (`UnitBack`) | The unit's memo is forgotten before anything is mapped |
| A slot in units is made whole (`UnpackUnits`) | `UnitForget` and `UnlockSlot` forget the slot |
| A unit leaves its slab (`UnitsEvict`) | Its memo is forgotten with its memory |
| A freed part of a slot is cleared (`GuestMemoryFreedPart`) | It clears Own slots only, and an Own slot has no memo |
| The fastmem window | `MakeIdle` drops the aliases, and no alias is made for an Idle or Packed slot |
| A page of the slot comes to the GPU's caches | `eden_guest_gpu_cached` forgets the slot, and a slot with such pages gets no memo |
| The store's files change | No slot the memo found or appended is rewritten while the store is on (with `EDEN_SWAP_REUSE` only slots no page of the session holds are written again, and the memo never names one of those). The store starts over only before it turns on, and the memo is not used once it is off |
| The game ends | The tables go with the packed table |

A unit moved between slabs (`SlabCompact`) keeps its memo: its bytes are copied under the slot's
lock while it is not mapped.

Not covered, and worked out each time as before:

- A slot that goes to the store whole (`SwapOutSlot`: units off, or the fastmem window in use),
  unless `EDEN_SWAP_MEMO_SLOT=1` (below). A slot that is Own when it is looked at (idle slots off)
  never has a memo.
- A Clean slot that one write made Own. Its other units are still in the store, but no write is
  tracked for each unit, so all 32 are hashed and compared again.
- A unit that came back from the store or the packed store and was only read. It is mapped
  read-write, so it cannot be told from a written one.
- A unit zstd can pack, unless `EDEN_SWAP_MEMO_PACK=1` (below). It is packed again at each look,
  because the packed bytes are not kept.
- A slot that goes (the last look) is worked out in full once: only looks that leave it are saved.

**The whole slot (`EDEN_SWAP_MEMO_SLOT=1`).** `SwapOutSlot` hashes each unit of the slot and looks
it up with a compare read. A request's step without writes leaves the slot at its first unit the
store does not hold, and the budget or the store's room can refuse it: the slot stays Idle and the
next look does the same work. With the switch, `PackSlot` gives `SwapOutSlot` the memo of a slot
that is Idle, and only of such a slot. It is the same memo as above (`hashed` and `found`; zstd is
not asked there), with the same rules: every writer in the table above reaches the slot through
`UnlockSlot` to a state other than Idle or Packed, through `MakeIdle`, or through
`eden_guest_gpu_cached`, and each forgets the slot. A slot that goes whole forgets its memo
(`PackSlot`). `EDEN_SWAP_MEMO=2` compares each unit's memo here as it does in `UnitsOut`, and
counts in `memo_stale`. The slot's own hash (`FullHash`) is taken from its bytes each time it goes,
so a slot that went with a stale memo fails its read back (`SwapReadSlot`): the session ends there
with a message, and the game does not run on with wrong bytes. The memo's tables are then made also where slots do not go in units. No new field:
the skips count in `memo_hash_skips` and `memo_find_skips`.

**A unit zstd packs (`EDEN_SWAP_MEMO_PACK=1`).** The packed bytes are not kept: they are up to
48 KiB a unit, 1.5 MiB a slot, and the looks that repeat are those of a pool with no memory left.
The memo keeps the packed size only (the `packs` bit and the unit's value; a unit has a size, a
hash or a store slot, never two). With `EDEN_SWAP_MEMO=1`, `UnitsOut` gives such a unit its place
and its size in the slot's packed piece without calling zstd, and tells the caller which units
those are. Where the slot is then left (too little would go, no slab for a unit that stays, no
unit can go, no room for the piece in the packed store) zstd was never called. Where it goes,
`UnitsPackLate` packs those units from the same bytes before the piece is used: in `PackSlotUnits`
while the slot is still readable and can be left, in `UnitsEvict` after the piece has its room. A
unit that does not come out at the memo's size counts in `memo_stale`, the memo is forgotten, and
the slot or the units stay as they were. So the bytes that are stored are always zstd's answer for
the bytes that are there, whatever the memo said: this use cannot damage the guest's memory, and
it needs no proof of the writers beyond the one above. `EDEN_SWAP_MEMO=2` puts nothing off and
compares the size zstd gives with the memo's (`memo_stale`). The writers that forget `raw`,
`hashed`, and `found` forget `packs` by the same calls (`UnitMemoForget`, `UnitMemoForgetUnits`).

- `memo_pack_defers`: units that were not given to zstd because the memo had their size.
- `memo_pack_late`: those of them that were packed after all. The difference is what was saved.

**A Clean slot made Own by one write (not done).** The slot's 31 other units are still in the
store, and all 32 are hashed and compared again. To keep them, a write must be known for each
unit. The service knows writes for each slot only: a Clean slot is mapped read-only as one 2 MiB
mapping of one block, its first write fault makes the whole slot Own and writable
(`MakeDirty`), and later writes do not fault. Protection for each 64 KiB would need the write
fault to open one unit and leave 31 read-only, which splits the slot's mapping in the kernel
(up to 32 pieces a slot, where one piece a slot is the rule: `docs/GUEST-MEMORY-UNITS.md`), a
fault for each unit written, and the fastmem window's aliases to follow the same protection. The
Clean slot itself is unchanged.

A slot that is in units has the same question unit by unit, and there the service knows the write:
`UnitBack` brings each unit back on its own fault. With `EDEN_SWAP_UNIT_MAP=1` a unit that comes
back from the store or the packed store for a read is mapped read-only, so its first write faults
and `UnitBack` marks that unit. A unit that comes back because a guest wrote it is mapped
read-write and was marked then. The map keeps where each unit's bytes are, and a unit no write
reached goes out again from that place with no work (see "The per-unit map" below).

Not measured on the console yet. Run a session with `EDEN_SWAP_MEMO=2` first: `memo_stale` must
stay 0. Then `EDEN_SWAP_MEMO=1` shows what was saved in the three `memo_*_skips` fields.

### The per-unit map (`EDEN_SWAP_UNIT_MAP`)

A slot that goes in units is worked out unit by unit each time it goes: zstd, a hash, a lookup with
a compare read, and often a data write. A slot packed before has most of its units in the store
already, unchanged. The map keeps, for each of the slot's 32 units, the place its bytes are (the
store slot + 1, the zero unit, or none) and a dirty bit. The service makes a map for a slot only
with the switch on, only when the slot goes in units, and not at all when the GPU's caches hold
pages of the slot: a write of the GPU's does not fault, so the map could miss it, and such a slot
is worked out as before (`UnitMapFor` clears what it knew). A slot that flakes between GPU-cached
and not therefore clears its map at each transition and works every unit out on the next pack. We
accept that cost: a generation counter could keep the places across the clear, but it cannot show
that no GPU write reached them meanwhile.

The map table carries its slot count with its pointer, and a pack pass publishes it once its maps
are filled. A later pass whose range has more slots publishes a larger table; the maps of the
smaller one start over, and that pass works those units out once. The count never comes from a
table other than the one the reader holds, so a slot is never silently worked out for want of a
map. A replaced table is not freed at once: a fault handler may still hold one of its maps while
it waits for its slot. A reader counts itself before it reads the table, reads the pointer again
to confirm that table is still the current one, and releases itself when it is done with the map.
A replaced table is freed only while no reader is counted. The reader that leaves last only marks
a reclaim as due (`unit_map_reclaim_due`): a fault handler must not free memory, because a signal
handler may be that reader. The next point that may free frees the tables whose reader has left: a
pack pass, `UnitMapMake`, the host check's reset, or a scan pass, which runs every 20 seconds
whether or not packing is on. A table left by its last reader is therefore freed at the next scan
pass at the latest, not held through an idle period. The service's stop frees every table left,
each once.

A place is only as good as the store that gave it. The store starts over when it is full, and the
hot copy moves slots to new numbers; each of those changes the store's epoch (`swap_map_epoch`).
Every map records the epoch it last saw, and a map of another epoch is cleared the next time the
pack or the fault handler asks for it, and counted in `unit_map_stale`. The pack reads the epoch
once, before `UnitsOut` plans the slot's units, and hands that same value to `UnitsOut` and to
`UnitMapStore`: a place is reused only while the map's epoch is that value, and a record is taken
only while the store still has that value. `UnitsOut` also compares each place it would reuse with
`swap_count`: a place past what the store holds now names no bytes, so the map drops it, the unit
counts in `unit_map_stale`, and the pack works it out as before. If the store starts over between
the read and the record, `UnitMapAbandon` drops the map, stamps it for the store that is here, and
counts its places in `unit_map_stale`; the pack stores no record planned from the old store and
leaves the slot Idle, and the next pack works every unit out against the new store. On the
service's path `pack_mutex` is held from the lookup to the record, and every epoch change takes
`pack_mutex`, so that cannot happen there; a false from `UnitMapStore` is then a broken invariant,
and the pack stops rather than write a record it cannot trust. The abandon and the check are the
guard for a caller outside that.

The rule that makes a unit due is: due = dirty, or no place. A unit goes out again from its place
only when it has a place and no write marked it. With the switch off the map keeps nothing, every
unit is due, and the code runs the path the service had before.

Every write that reaches a unit marks it:

| The write | How the map learns of it |
|---|---|
| A write to a unit of a slot in units that is in memory | `UnitBack` sees `write`, marks the unit, and maps it read-write |
| A write to a unit that came back from the store or the packed store for a read | the unit was mapped read-only, so the write faults, and `UnitBack` marks it |
| A write to a slot that leaves Idle (`MakeDirty`, `WakeIdle`) | the slot's units are mapped writable from `UnlockSlot`; `UnitBack` marks a unit when it comes back |

The places that clear a unit's place, and so make it due, are the ones that forget the slot:
`UnitForget` on a read back (`UnpackUnits`) and on a return (`ReturnSlot`, `ForgetPacked`). A unit
that goes to the store is recorded by `UnitMapStore` with the record the store wrote, and its mark
is cleared. A unit that stays in memory keeps what the map knew, because its bytes did not change.

The pack and the slot's lock. `UnitsOut` runs under the slot's lock, and `UnitBack` (the fault
handler's mark) takes the same lock. A write that comes between the scan and the pack is therefore
either marked before `UnitsOut` reads the map, so that pack rewrites the unit, or it waits for the
pack and marks the unit after it: that pack took the unit's old record, and the unit stays due for
the next. Neither write is lost. A unit mapped read-write had its mark from the moment it came
back, so a pack never takes it from an old record.

The store's on-disk format does not change: the map chooses which units are written and remembers
where the others are, and a record is still the store slot + 1, the zero unit, or a packed piece.
A store written with the switch on reads with the switch off; `eden_swap_check` steps 108 to 127
prove it on the host, and steps 114 to 116 play the write between the pack's lookup and its store
on a second thread. Steps 117 to 120 drive a dead place and the pack's abandon of a store that
started over mid-plan; steps 121 to 127 prove that a replaced table stays while a reader holds it
and is freed once, and that the check relocks `pack_mutex` only when it does not hold it.

The line adds `unit_map_reused` (units the pack took from the map with no work), `unit_map_written`
(units a write marked, so the pack worked them out), `unit_map_on` (the switch's state) and
`unit_map_stale` (places the map dropped because the store no longer held them, so the pack worked
those units out). The three counts are session-monotonic: neither `SwapStart` nor the host check's
`SwapCheckReset` resets them, so the checker's rule that a count never lowers on the line before
holds. With the switch off all three counts are `0`, and `unit_map_on` is `0` too: each field is
present, with value `0`, not absent.

Not measured on the console yet. AC 5 is an owner step: a console session with `EDEN_SWAP_TIMERS=1`
and the switch off, then the same work with it on, comparing `compress_hash_ms` and `total_ms`.

`EDEN_SWAP_AGES now written=a/b/c/d/e/f dropped=… by_rewrites=g/h/i/j dropped=… slots=k/l/m/n`:
the slots written by how long they had been unwritten (under 30 s, 60 s, 2, 5, 10 minutes, more)
and by how often they had been written again before (never, once, twice, more), each with how
many a later write dropped; then all slots that hold data, by the same count.

`EDEN_CRAM_PACK recover asked=… pool_free=… packed=… idle_blocks=… to_swap=… last_resort=…
swap_written=… candidates=…` is one request for memory back after a failed allocation: what was
asked, what the pool had free then, what went back to the pool from slots and from the service's
idle blocks, how much of it by way of the store and how much of that was written, and how many
Idle slots there were to take.

`EDEN_SWAP_PASS free=… packed=… store=… written=… found=… tokens=…` (with `EDEN_SWAP_LOG=1`) is
one pass of the scanner: what the pool has free, slots packed by the pass, the store's size,
the session's writes and finds, and what the budget has left.

`EDEN_SPARSE_TABLES a commit found no memory and got it after asking (N so far, try T)` says that
a table's or the guest's next 2 MiB found the pool empty and had memory given back (printed the
1st, 2nd, 4th, 8th ... time).

`EDEN_NX2_TC_SHAPES=1` (with `EDEN_NX2_TC_LOG=1`) lists the shapes of the images the texture cache
made in each 600 frames. `EDEN_NX2_MEM_TRACE=1` now also prints the allocator's pressure counters,
the collector's margins, and what the cache holds unused.
